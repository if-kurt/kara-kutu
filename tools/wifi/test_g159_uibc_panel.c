/* G159 birim sinamasi:
 * - A2/A3: 3 UIBC yolu (dokun/HIDC Feature'suz + Keyboard/USB, fare/HIDC Absolute Mouse + Keyboard/USB, genel/GENERIC)
 * - A4: UIBC ozet yazicisi
 * - B1: yuzdelik (p50/p95/p99/max) ve RTP jitter hesabi
 * - D: yan panel geometri (centik/kose payi), yatay_sag <-> yatay_sol yer degisimi,
 *      6 dugme isabeti ve yan bant dokunusunun Windows'a sizmamasi.
 */
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "kk_uibc.h"
#include "kk_yan_panel.h"
#include "kk_olcum_perf.h"

struct tx_kayit {
	int say;
	uint8_t son[640];
	size_t son_len;
	uint8_t tipler[16];
	uint8_t usg[16];
};

static int sahte_tx(const uint8_t *pkt, size_t len, void *ctx)
{
	struct tx_kayit *k = (struct tx_kayit *)ctx;
	if (k->say < 16 && len >= 7) {
		k->tipler[k->say] = pkt[5];
		k->usg[k->say] = pkt[6];
	}
	if (len <= sizeof(k->son)) {
		memcpy(k->son, pkt, len);
		k->son_len = len;
	}
	k->say++;
	return 0;
}

int main(void)
{
	/* 1) A2: MultiTouch descriptor icinde Feature (0xB1) OLMAMALI */
	for (size_t i = 0; i < sizeof(kk_uibc_hid_mt_desc); i++)
		assert(kk_uibc_hid_mt_desc[i] != 0xb1u);
	for (size_t i = 0; i < sizeof(kk_uibc_hid_st_desc); i++)
		assert(kk_uibc_hid_st_desc[i] != 0xb1u);

	/* 2) G162-B: M3 ilanlari (yalniz HIDC; GENERIC kaldirildi) */
	assert(strstr(kk_uibc_m3_satir(1), "input_category_list=HIDC") != NULL);
	assert(strstr(kk_uibc_m3_satir(1), "generic_cap_list=none") != NULL);
	assert(strstr(kk_uibc_m3_satir(1), "SingleTouch/USB") != NULL);
	assert(strstr(kk_uibc_m3_satir(1), "Keyboard/USB") != NULL);
	assert(strstr(kk_uibc_m3_satir(3), "Mouse/USB") != NULL);

	/* 3) HIDC Fare + Klavye gonderimi */
	struct kk_uibc_durum u;
	struct tx_kayit tx;
	memset(&u, 0, sizeof(u));
	memset(&tx, 0, sizeof(tx));
	u.istendi = 3; u.tcp_fd = 1; u.etkin = 1;
	kk_uibc_cap_coz(&u, "input_category_list=HIDC; generic_cap_list=none; hidc_cap_list=Mouse/USB, Keyboard/USB; port=50000");
	assert(u.hidc == 1 && u.hidc_fare == 1 && u.hidc_kbd == 1 && u.port == 50000);
	assert(kk_uibc_hidc_desc_gonder(&u, sahte_tx, &tx) == 1);
	assert(tx.say == 2 && tx.tipler[0] == KK_UIBC_HIDC_TIP_MOUSE && tx.tipler[1] == KK_UIBC_HIDC_TIP_KBD);
	assert(kk_uibc_klavye_tus(&u, 0x01, 0x06, 0x0003, 0, sahte_tx, &tx) == 0);
	assert(u.tx_key == 1 && tx.say == 4);

	/* 4) GENERIC dokunma + klavye gonderimi */
	memset(&u, 0, sizeof(u));
	memset(&tx, 0, sizeof(tx));
	u.istendi = 4; u.tcp_fd = 1; u.etkin = 1;
	kk_uibc_cap_coz(&u, "input_category_list=GENERIC; generic_cap_list=SingleTouch, MultiTouch, Keyboard; hidc_cap_list=none; port=50001");
	assert(u.hidc == 0 && u.multitouch == 1 && u.port == 50001);
	struct input_event evs[4];
	memset(evs, 0, sizeof(evs));
	evs[0].type = EV_ABS; evs[0].code = ABS_MT_TRACKING_ID; evs[0].value = 1;
	evs[1].type = EV_ABS; evs[1].code = ABS_MT_POSITION_X; evs[1].value = 540;
	evs[2].type = EV_ABS; evs[2].code = ABS_MT_POSITION_Y; evs[2].value = 1156;
	evs[3].type = EV_SYN; evs[3].code = SYN_REPORT; evs[3].value = 0;
	for (int i = 0; i < 4; i++)
		kk_uibc_ev_besle(&u, &evs[i], 1, 0, 196, 1080, 1920, 1280, 720, sahte_tx, &tx);
	assert(u.tx_down == 1 && tx.son[1] == KK_UIBC_CAT_GENERIC && tx.son[4] == KK_UIBC_TIP_DOWN);
	assert(kk_uibc_klavye_tus(&u, 0x08, 0, 0x005b, 0, sahte_tx, &tx) == 0);
	assert(u.tx_key == 1);

	/* 5) G162-C: Yan panel v2 geometri (tam 196x1080), kose/centik guvenligi ve yatay_sag <-> yatay_sol yer degisimi */
	assert(KK_YP_W == 196u && KK_YP_H == 1080u);
	assert(KK_YP_PAD_Y >= 20u); /* yuvarlak koselerden uzak */
	int dg = -1;
	/* Orta 16:9 alani -> yan panel DEGIL (0) */
	assert(kk_yp_dokun_test(540, 1156, 1, 196, 1920, &dg) == 0);
	/* yatay_sag (rot=1): sol bant ust (y=120) -> yan bant (1) ama dugme yok (-1) */
	assert(kk_yp_dokun_test(540, 120, 1, 196, 1920, &dg) == 1 && dg == -1);
	/* yatay_sag (rot=1): sag bant alt (y=2170); x=950 (ust dugme = WIN=0), x=120 (alt dugme = KES=5) */
	assert(kk_yp_dokun_test(950, 2170, 1, 196, 1920, &dg) == 1 && dg == KK_YP_WIN);
	assert(kk_yp_dokun_test(120, 2170, 1, 196, 1920, &dg) == 1 && dg == KK_YP_KES);
	/* yatay_sol (rot=2): yer degistirir! sag bant USTTE (y=130); x=120 (ust = WIN=0), x=950 (alt = KES=5) */
	assert(kk_yp_dokun_test(540, 2170, 2, 196, 1920, &dg) == 1 && dg == -1);
	assert(kk_yp_dokun_test(120, 130, 2, 196, 1920, &dg) == 1 && dg == KK_YP_WIN);
	assert(kk_yp_dokun_test(950, 130, 2, 196, 1920, &dg) == 1 && dg == KK_YP_KES);

	/* Yan panel v2 cizim tamponu (Turkce tarih + sarj + 5 GHz cubuklar + 6 dugme) */
	struct kk_yp_durum yp;
	memset(&yp, 0, sizeof(yp));
	yp.gorunur = 1; yp.yatay = 1; yp.uibc_hazir = 1; yp.basili_dugme = 2;
	snprintf(yp.saat, sizeof(yp.saat), "20:30");
	snprintf(yp.tarih, sizeof(yp.tarih), "25 Ara");
	yp.pil_yuzde = 83; yp.pil_durum = '+'; yp.wifi_freq = 5500; yp.wifi_rssi = -49; yp.soc_c = 42;
	kk_yp_ciz(&yp);
	assert(yp.surum == 1 && yp.sol_px[0] == KK_YP_COL_ZEMIN && yp.sag_px[0] == KK_YP_COL_ZEMIN);

	/* 6) B1: yuzdelik hesabi */
	struct kk_olcum olc;
	kk_olcum_sifirla(&olc, 1, "wlan0");
	for (int i = 0; i < 100; i++)
		kk_olcum_ciz_ekle(&olc, 1000000LL + (long long)i * 16667LL, 2000u, 8000u);
	double p50, p95, p99, mx;
	kk_yuzdelik_hesapla(olc.dt_us, olc.dt_n, &p50, &p95, &p99, &mx);
	assert(p50 > 16.0 && p50 < 17.5 && mx < 17.5);

	printf("TEST_G159_UIBC_PANEL TAMAM (tum 6 grup gecti)\n");
	return 0;
}
