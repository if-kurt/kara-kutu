/* Kara Kutu G186-C: 9 V FCP kalici ayar (dinlenmis gerilim, canli R, 4300 mV sert sinir, kilitler) birim testleri */
#include <stdio.h>
#include <string.h>
#include "kk-fcp-karar.h"

static int g_pass = 0, g_fail = 0;
#define CHK(cond, msg) do { \
	if (cond) { g_pass++; } \
	else { g_fail++; fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); } \
} while (0)

static struct kk_fcp_girdi taban_aktif(void)
{
	struct kk_fcp_girdi g;
	memset(&g, 0, sizeof(g));
	g.mevcut = KK_FCP_AKTIF_9V;
	g.hizli_sarj_istek = true;
	g.vbus_var = true;
	g.dcp_kesin = true;
	g.fcp_algilandi = true;
	g.ovp_akim_kuruldu = true;
	g.pil_sic_gecerli = true;
	g.pil_mc = 25000;
	g.chip_sic_gecerli = true;
	g.chip_mc = 39000;
	g.soc_mc = 42000;
	g.vbat_mv = 4199;
	g.ibat_ma = -1391;
	g.r_mohm = 170;
	g.ust_mv = 4284;
	g.vbus_mv = 8640;
	g.iin_ma = 1800;
	g.buck_ok = true;
	return g;
}

int main(void)
{
	struct kk_fcp_girdi g;
	struct kk_fcp_eylem e;

	/* 1. Dinlenmis gerilim hesabi (G185 canli ornegi: 4199 mV, -1391 mA, 170 mOhm -> 3963 mV) */
	CHK(kk_fcp_dinlenik_mv(4199, -1391, 170) == 3963, "G185 sarj dinlenik gerilim 3963 mV");
	CHK(kk_fcp_dinlenik_mv(3892, 382, 170) == 3956, "G185 desarj dinlenik gerilim 3956 mV");
	CHK(kk_fcp_dinlenik_mv(4100, -1000, 0) == 3930, "r=0 -> varsayilan 170 mOhm");
	CHK(kk_fcp_dinlenik_mv(4100, -1000, 999) == 3930, "r>350 -> varsayilan 170 mOhm");

	/* 2. Canli R tahmini */
	CHK(kk_fcp_r_tahmin_guncelle(170, 225, -1391) == 167, "G185 adimi (161 mOhm) EMA -> 167");
	CHK(kk_fcp_r_tahmin_guncelle(170, 20, -100) == 170, "|di|<300 -> R degismez");
	CHK(kk_fcp_r_tahmin_guncelle(170, 1000, -500) == 170, "r_ornek=2000 > 350 -> red");
	CHK(kk_fcp_r_tahmin_guncelle(170, -50, -500) == 170, "ters isaret -> red");

	/* 3. G185 senaryosu: yuk altinda vbat=4220 mV ama dinlenik 3984 < 4284 -> 9V DEVAM */
	g = taban_aktif();
	g.vbat_mv = 4220;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_YOK && strcmp(e.neden, "9v-aktif") == 0, "vbat=4220 dinlenik=3984 -> 9V devam");

	/* 4. Sert anlik yuklu sinir 4300 mV -> hata degil (kilitle=false), temiz 5V */
	g = taban_aktif();
	g.vbat_mv = 4300;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && !e.kilitle && strcmp(e.neden, "ust-sinir-5v") == 0, "vbat=4300 -> temiz 5V");

	/* 5. Mobil kip dinlenik ust sinir 4284 mV -> temiz 5V */
	g = taban_aktif();
	g.vbat_mv = 4290;
	g.ibat_ma = 0;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && !e.kilitle && strcmp(e.neden, "ust-sinir-5v") == 0, "dinlenik>=4284 -> temiz 5V");

	/* 6. Sunucu kip ust siniri 3929 mV: dinlenik=3963 >= 3929 -> temiz 5V */
	g = taban_aktif();
	g.ust_mv = 3929;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && !e.kilitle && strcmp(e.neden, "ust-sinir-5v") == 0, "Sunucu ust=3929 -> temiz 5V");

	/* 7. Kilitler aynen korunuyor */
	CHK(kk_fcp_mux_izin(true, false, false, false) == -EPERM, "SDP -> -EPERM");
	CHK(kk_fcp_mux_izin(true, true, true, false) == -EBUSY, "gadget -> -EBUSY");
	CHK(kk_fcp_mux_izin(true, true, false, true) == -EPERM, "OTG -> -EPERM");
	CHK(kk_fcp_mux_izin(true, true, false, false) == 0, "DCP + gadget=0 + OTG=0 -> izin");
	CHK(KK_FCP_DENEME_MAX == 2u, "takis basina en cok 2 deneme");

	/* 8. IIN, VBUS, ch5, pil, SoC kesmeleri aynen */
	g = taban_aktif(); g.iin_ma = 2050; kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "IIN>2000 -> kilitli 5V");
	g = taban_aktif(); g.chip_mc = 55000; kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && strcmp(e.neden, "sarj-cipi-sicak") == 0, "ch5>=55C -> 5V");
	g = taban_aktif(); g.vbus_mv = 9850; kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "VBUS>9800 -> kilitli 5V");
	g = taban_aktif(); g.soc_mc = 60000; kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "SoC>=60C -> 5V");

	printf("TEST_FCP_G186 PASS=%d FAIL=%d\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}
