/* Kara Kutu G181-C: Huawei FCP 9 V hizli sarj host birim testi */
#include <stdio.h>
#include <string.h>
#include "kk-fcp-karar.h"

static int pass_n, fail_n;
#define CHK(cond, msg) do { \
	if (cond) { pass_n++; } \
	else { fail_n++; fprintf(stderr, "FAIL: %s\n", msg); } \
} while (0)

static struct kk_fcp_girdi temel_gecerli(void)
{
	struct kk_fcp_girdi g;
	memset(&g, 0, sizeof(g));
	g.mevcut = KK_FCP_KAPALI_5V;
	g.hizli_sarj_istek = true;
	g.mobil_kip = true;
	g.vbus_var = true;
	g.dcp_kesin = true;
	g.fcp_algilandi = true;
	g.pil_sic_gecerli = true;
	g.pil_mc = 26000;	/* 26 C */
	g.soc_mc = 40000;	/* 40 C */
	g.vbat_mv = 3900;
	g.vbus_mv = 9000;
	g.buck_ok = true;
	return g;
}

int main(void)
{
	struct kk_fcp_girdi g;
	struct kk_fcp_eylem e;

	/* 1) Varsayilan 5 V: hizli_sarj_istek=false -> 0 yazma */
	g = temel_gecerli();
	g.hizli_sarj_istek = false;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_YOK, "varsayilan 5V (istek=0)");

	/* Sunucu kipinde 9 V asla acilmaz */
	g = temel_gecerli();
	g.mobil_kip = false;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_YOK, "sunucu kipinde 9V kapali");

	/* FCP adaptor algilanmazsa 5 V */
	g = temel_gecerli();
	g.fcp_algilandi = false;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_YOK, "FCP yoksa 5V");

	/* 2) Gecis sirasi: ONCE OVP + akim sinirlari, SONRA 9 V */
	g = temel_gecerli();
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_OVP_VE_AKIM_KUR, "adim 1: once OVP + akim sinirlari");

	g.mevcut = KK_FCP_HAZIRLA_OVP_AKIM;
	g.ovp_akim_kuruldu = false;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_OVP_VE_AKIM_KUR, "OVP/akim bitmeden 9V yok");

	g.ovp_akim_kuruldu = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_9V_YUKSELT, "adim 2: OVP+akim kuruldu -> 9V yukselt");

	g.mevcut = KK_FCP_AKTIF_9V;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_YOK && strcmp(e.neden, "9v-aktif") == 0, "9V kararli aktif");

	/* 3) Pil sicakligi 10-40 C disinda -> 5 V */
	g = temel_gecerli(); g.mevcut = KK_FCP_AKTIF_9V; g.pil_mc = 9900;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "pil < 10 C -> 5V");

	g = temel_gecerli(); g.mevcut = KK_FCP_AKTIF_9V; g.pil_mc = 40100;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "pil > 40 C -> 5V");

	/* 4) Ust sarj siniri / CV -> 5 V */
	g = temel_gecerli(); g.mevcut = KK_FCP_AKTIF_9V; g.vbat_mv = 4200;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "vbat >= 4200 mV -> 5V");

	g = temel_gecerli(); g.mevcut = KK_FCP_AKTIF_9V; g.ust_sinir_ulasti = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "ust sinir -> 5V");

	/* 5) Hata / kablo cikisi / reboot / iletisim kopmasi / geri okuma hatasi -> 5 V */
	g = temel_gecerli(); g.mevcut = KK_FCP_AKTIF_9V; g.vbus_var = false;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && !e.kilitle, "kablo cikti -> 5V, kilit sifirlanir");

	g = temel_gecerli(); g.mevcut = KK_FCP_AKTIF_9V; g.reboot_istegi = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "reboot -> 5V + kilit");

	g = temel_gecerli(); g.mevcut = KK_FCP_AKTIF_9V; g.iletisim_hatasi = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "iletisim kopmasi -> 5V + kilit");

	g = temel_gecerli(); g.mevcut = KK_FCP_AKTIF_9V; g.geri_okuma_hatasi = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "geri okuma hatasi -> 5V + kilit");

	g = temel_gecerli(); g.mevcut = KK_FCP_AKTIF_9V; g.vbus_mv = 9900;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "VBUS > 9.8 V -> 5V + kilit");

	g = temel_gecerli(); g.mevcut = KK_FCP_AKTIF_9V; g.dpm_veya_therm = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "DPM/THERM -> 5V + kilit");

	/* Oturum kilidi kablo cikana dek yeniden 9V engeller */
	g = temel_gecerli(); g.oturum_kilitli = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_YOK && e.kilitle, "oturum kilidi 9V engeller");

	/* 6) Yazmac beyaz listesi & yasaklar (-EPERM) */
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CTRL, 0x03u, 0) == 0, "0x43 b0-b1 izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CTRL, 0x04u, 0) == -EPERM, "0x43 b2 yasak");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CMD, KK_FCP_CMD_SBRRD, 0) == 0, "CMD SBRRD izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CMD, 0x05u, 0) == -EPERM, "CMD liste disi -EPERM");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_ADDR, KK_FCP_SLAVE_VOUT, 0) == 0, "slave 0x2C izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_ADDR, 0x99u, 0) == -EPERM, "slave liste disi -EPERM");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_DATA0, 90u, KK_FCP_SLAVE_VOUT) == 0, "slave VOUT 9V (90) izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_DATA0, 50u, KK_FCP_SLAVE_VOUT) == 0, "slave VOUT 5V (50) izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_DATA0, 120u, KK_FCP_SLAVE_VOUT) == -EPERM, "slave VOUT 12V (120) -EPERM");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_VBUS_VSET, 0x00u, 0) == 0, "0xA0 5V izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_VBUS_VSET, 0x01u, 0) == 0, "0xA0 9V izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_VBUS_VSET, 0x02u, 0) == -EPERM, "0xA0 12V -EPERM");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_IIN, 14u << 2, 0) == 0, "0x60 IIN=2000mA (kod 14) izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_IIN, 15u << 2, 0) == -EPERM, "0x60 IIN>2000mA (kod 15) -EPERM");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_ICHG, 19u, 0) == 0, "0x91 ICHG=2000mA (kod 19) izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_ICHG, 20u, 0) == -EPERM, "0x91 ICHG>2000mA (kod 20) -EPERM");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_VTERM, 0x5Du, 0) == -EPERM, "0x92 VTERM yasak -EPERM");
	CHK(kk_fcp_yaz_denetle(0x0Cu, 0xFFu, 0) == -EPERM, "0x0C IRQ0 yasak -EPERM");
	CHK(kk_fcp_yaz_denetle(0x7Fu, 0x00u, 0) == -EPERM, "liste disi 0x7F -EPERM");

	printf("test-fcp: PASS=%d FAIL=%d\n", pass_n, fail_n);
	return fail_n ? 1 : 0;
}
