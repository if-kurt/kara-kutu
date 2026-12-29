#include <stdio.h>
#include <assert.h>
#include "kk-fcp-karar.h"

static int pass_n, fail_n;
#define T(cond, ad) do { \
	if (cond) { pass_n++; } \
	else { fail_n++; fprintf(stderr, "FAIL: %s\n", ad); } \
} while (0)

int main(void)
{
	struct kk_fcp_girdi g;
	struct kk_fcp_eylem e;

	/* 1. Tek kullanimlik arm durum makinesi */
	T(kk_fcp_mux_arm_karar(false, false, true, true, false, false) == KK_FCP_ARM_YOK,
	  "arm kapali -> YOK");
	T(kk_fcp_mux_arm_karar(true, false, true, false, true, false) == KK_FCP_ARM_BEKLE,
	  "host-PC USB (gadget=1 dcp=0) -> BEKLE");
	T(kk_fcp_mux_arm_karar(true, false, false, false, false, false) == KK_FCP_ARM_BEKLE,
	  "host-PC->adaptor yuruyus (vbus=0 dcp_goruldu=0) -> BEKLE");
	T(kk_fcp_mux_arm_karar(true, false, true, true, true, true) == KK_FCP_ARM_BEKLE,
	  "gadget aktifken dcp=1 olsa da -> BEKLE (asla tetiklemez)");
	T(kk_fcp_mux_arm_karar(true, false, true, true, false, true) == KK_FCP_ARM_TETIKLE_TUKET,
	  "DCP takildi + gadget=0 -> TETIKLE_TUKET");
	T(kk_fcp_mux_arm_karar(true, true, true, false, true, false) == KK_FCP_ARM_IPTAL_SURE,
	  "5 dk doldu -> IPTAL_SURE");
	T(kk_fcp_mux_arm_karar(true, false, false, false, false, true) == KK_FCP_ARM_IPTAL_KABLO,
	  "DCP sonrasi kablo cikti -> IPTAL_KABLO");

	/* 2. 0xE1 yazma kapisi ve yasak yazmaclar */
	T(kk_fcp_yaz_denetle(KK_FCP_REG_APPLE_DET, 0x00, 0) == -EPERM,
	  "0xE1 mux_izin=false -> -EPERM");
	T(kk_fcp_yaz_denetle_mux(KK_FCP_REG_APPLE_DET, 0x00, 0, false) == -EPERM,
	  "0xE1 acik mux_izin=false -> -EPERM");
	T(kk_fcp_yaz_denetle_mux(KK_FCP_REG_APPLE_DET, 0x00, 0, true) == 0,
	  "0xE1 mux_izin=true -> 0");
	T(kk_fcp_yaz_denetle_mux(KK_FCP_REG_VTERM, 0x5d, 0, true) == -EPERM,
	  "VTERM 0x92 her zaman -EPERM");
	T(kk_fcp_yaz_denetle_mux(0x0Cu, 0x00, 0, true) == -EPERM,
	  "IRQ0 0x0C her zaman -EPERM");
	T(kk_fcp_yaz_denetle_mux(KK_FCP_REG_VBUS_VSET, 0x02, 0, true) == -EPERM,
	  "12V VBUS_VSET=2 her zaman -EPERM");
	T(kk_fcp_yaz_denetle_mux(KK_FCP_REG_DATA0, 120, KK_FCP_SLAVE_VOUT, true) == -EPERM,
	  "12V VOUT=120 her zaman -EPERM");

	/* 3. Ilk saniyeden IIN / VBUS / ch5 esik kesmeleri */
	g = (struct kk_fcp_girdi){
		.mevcut = KK_FCP_AKTIF_9V,
		.hizli_sarj_istek = true,
		.vbus_var = true,
		.dcp_kesin = true,
		.fcp_algilandi = true,
		.ovp_akim_kuruldu = true,
		.pil_sic_gecerli = true,
		.pil_mc = 28000,
		.chip_sic_gecerli = true,
		.chip_mc = 42000,
		.soc_mc = 42000,
		.vbat_mv = 3950,
		.vbus_mv = 9000,
		.iin_ma = 1800,
		.buck_ok = true,
	};
	kk_fcp_karar(&g, &e);
	T(e.tur == KK_FCP_EYLEM_YOK, "normal 9V (9000mV 1800mA 42C) -> devam");

	g.iin_ma = 2100;
	kk_fcp_karar(&g, &e);
	T(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "IIN > 2000 mA -> 5V + kilit");
	g.iin_ma = 1800;

	g.chip_mc = 55000;
	kk_fcp_karar(&g, &e);
	T(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "ch5 >= 55 C -> 5V");
	g.chip_mc = 42000;

	g.vbus_mv = 9850;
	kk_fcp_karar(&g, &e);
	T(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "VBUS > 9800 mV -> 5V + kilit");
	g.vbus_mv = 7950;
	kk_fcp_karar(&g, &e);
	T(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "VBUS < 8000 mV -> 5V + kilit");

	/* 4. kk_fcp_mux_izin kilitleri */
	T(kk_fcp_mux_izin(false, true, false, false) == -EPERM, "mux kapali -> -EPERM");
	T(kk_fcp_mux_izin(true, true, true, false) == -EBUSY, "gadget aktif -> -EBUSY");
	T(kk_fcp_mux_izin(true, false, false, false) == -EPERM, "DCP degil -> -EPERM");
	T(kk_fcp_mux_izin(true, true, false, true) == -EPERM, "OTG aktif -> -EPERM");
	T(kk_fcp_mux_izin(true, true, false, false) == 0, "armed + DCP + gadget=0 + OTG=0 -> 0");

	printf("TEST_FCP_G184: PASS=%d FAIL=%d\n", pass_n, fail_n);
	return fail_n ? 1 : 0;
}
