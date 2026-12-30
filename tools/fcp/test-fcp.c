/* Kara Kutu G182-A: Huawei FCP 9 V karar + beyaz liste + sarj yongasi sicaklik + nabiz birim testleri */
#include <stdio.h>
#include <string.h>
#include "kk-fcp-karar.h"
#include "kk-m5a-hkadc.h"

static int g_pass, g_fail;
#define CHK(cond, msg) do { if (cond) g_pass++; else { g_fail++; fprintf(stderr, "FAIL: %s\n", msg); } } while (0)

static struct kk_fcp_girdi temel_girdi(void)
{
	struct kk_fcp_girdi g;

	memset(&g, 0, sizeof(g));
	g.mevcut = KK_FCP_KAPALI_5V;
	g.hizli_sarj_istek = true;
	g.vbus_var = true;
	g.dcp_kesin = true;
	g.fcp_algilandi = true;
	g.pil_sic_gecerli = true;
	g.pil_mc = 26000;
	g.chip_sic_gecerli = true;
	g.chip_mc = 36000;
	g.soc_mc = 40000;
	g.vbat_mv = 3900;
	g.vbus_mv = 9000;
	g.buck_ok = true;
	return g;
}

int main(void)
{
	struct kk_fcp_girdi g;
	struct kk_fcp_eylem e;

	/* 1) Varsayilan kapali = 5 V */
	g = temel_girdi();
	g.hizli_sarj_istek = false;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_YOK, "varsayilan 5V (istek kapali)");

	/* 2) Gecis sirasi: ONCE OVP + akim, SONRA 9 V */
	g = temel_girdi();
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_OVP_VE_AKIM_KUR, "1. adim once OVP ve akim siniri");

	g.mevcut = KK_FCP_HAZIRLA_OVP_AKIM;
	g.ovp_akim_kuruldu = false;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_OVP_VE_AKIM_KUR, "ovp kurulu degilken 9V yok");

	g.ovp_akim_kuruldu = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_9V_YUKSELT, "2. adim OVP sonrasi 9V yukselt");

	g.mevcut = KK_FCP_AKTIF_9V;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_YOK && strcmp(e.neden, "9v-aktif") == 0, "9V saglikli surer");

	/* 3) G182-A.1: Sarj yongasi sicakligi >= 55 C veya gecersiz -> 5 V */
	g = temel_girdi();
	g.mevcut = KK_FCP_AKTIF_9V;
	g.chip_mc = 54999;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_YOK, "sarj yongasi 54.999 C izinli");

	g.chip_mc = 55000;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && strcmp(e.neden, "sarj-cipi-sicak") == 0, "sarj yongasi 55.0 C -> 5V");

	g = temel_girdi();
	g.mevcut = KK_FCP_AKTIF_9V;
	g.chip_sic_gecerli = false;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && strcmp(e.neden, "sarj-cipi-sicak") == 0, "sarj yongasi gecersiz -> 5V");

	/* 4) G182-A.2: Nabiz kesilmesi -> 5 V + kilit */
	g = temel_girdi();
	g.mevcut = KK_FCP_AKTIF_9V;
	g.nabiz_kayip = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle && strcmp(e.neden, "nabiz-kesildi") == 0, "nabiz kesildi -> 5V kilit");

	/* 5) Pil 10-40 C disi, SoC >= 60 C, ust sinir -> 5 V */
	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.pil_mc = 9999;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "pil < 10 C -> 5V");

	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.pil_mc = 40001;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "pil > 40 C -> 5V");

	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.pil_sic_gecerli = false;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "pil sicaklik gecersiz -> 5V");

	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.soc_mc = 60000;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "SoC >= 60 C -> 5V");

	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.vbat_mv = 4300;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "vbat >= 4300 mV -> 5V");

	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.ust_sinir_ulasti = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA, "ust sarj siniri -> 5V");

	/* 6) Kablo cikisi, VBUS aralik disi, DPM/THERM, hata, reboot */
	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.vbus_var = false;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && !e.kilitle, "kablo cikisi -> 5V, kilitsiz");

	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.vbus_mv = 7900;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "VBUS < 8V -> 5V kilit");

	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.vbus_mv = 9900;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "VBUS > 9.8V -> 5V kilit");

	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.dpm_veya_therm = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "DPM/THERM -> 5V kilit");

	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.iletisim_hatasi = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "iletisim hatasi -> 5V kilit");

	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.geri_okuma_hatasi = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "geri okuma hatasi -> 5V kilit");

	g = temel_girdi(); g.mevcut = KK_FCP_AKTIF_9V; g.reboot_istegi = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_5V_SIFIRLA && e.kilitle, "reboot -> 5V kilit");

	g = temel_girdi(); g.oturum_kilitli = true;
	kk_fcp_karar(&g, &e);
	CHK(e.tur == KK_FCP_EYLEM_YOK && e.kilitle, "oturum kilitliyken 9V yasak");

	/* 7) 4.9 dogrulanmis bit alanlari + beyaz liste yazma denetimi */
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CTRL, 0x0Cu, 0) == 0, "0x43 det_en|cmp_en (b3|b2) izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CTRL, 0x01u, 0) == -EPERM, "0x43 clk_test b0 RED");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CTRL, 0x10u, 0) == -EPERM, "0x43 yedek bit RED");

	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CNTL, 0x08u, 0) == 0, "0x21 enable (b3) izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CNTL, 0x09u, 0) == 0, "0x21 enable|sndcmd izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CNTL, 0x0Cu, 0) == 0, "0x21 enable|mstr_rst izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CNTL, 0x02u, 0) == -EPERM, "0x21 yedek b1 RED");

	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CMD, 0x0Cu, 0) == 0, "SBRRD izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CMD, 0x0Bu, 0) == 0, "SBRWR izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_CMD, 0x10u, 0) == -EPERM, "bilinmeyen FCP komut RED");

	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_ADDR, 0x2Cu, 0) == 0, "slave 0x2C izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_ADDR, 0x99u, 0) == -EPERM, "slave 0x99 RED");

	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_DATA0, 50u, 0x2Cu) == 0, "VOUT 5V izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_DATA0, 90u, 0x2Cu) == 0, "VOUT 9V izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_DATA0, 120u, 0x2Cu) == -EPERM, "VOUT 12V KESIN RED");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_DATA0, 91u, 0x2Cu) == -EPERM, "VOUT >9V RED");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_DATA0, 0x01u, 0x2Bu) == 0, "OUTCTRL 0x01 izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_DATA0, 0x02u, 0x2Bu) == -EPERM, "OUTCTRL 0x02 RED");

	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_VBUS_VSET, 0x00u, 0) == 0, "0xA0 5V izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_VBUS_VSET, 0x01u, 0) == 0, "0xA0 9V izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_VBUS_VSET, 0x02u, 0) == -EPERM, "0xA0 12V KESIN RED");

	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_IIN, (14u << 2), 0) == 0, "IIN 2000 mA izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_IIN, (15u << 2), 0) == -EPERM, "IIN > 2000 mA RED");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_ICHG, 14u, 0) == 0, "ICHG 2000 mA (kod 14) izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_ICHG, 15u, 0) == -EPERM, "ICHG > 2000 mA (kod 15) RED");

	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_ADC_CTRL, 0x12u, 0) == 0, "0xB0 VBUS ADC ac izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_ADC_START, 0x01u, 0) == 0, "0xB1 ADC start izinli");
	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_ADC_START, 0x02u, 0) == -EPERM, "0xB1 gecersiz bit RED");

	CHK(kk_fcp_yaz_denetle(KK_FCP_REG_VTERM, 0x60u, 0) == -EPERM, "0x92 VTERM KESIN RED");
	CHK(kk_fcp_yaz_denetle(0x0Cu, 0xFFu, 0) == -EPERM, "0x0C IRQ0 KESIN RED");
	CHK(kk_fcp_yaz_denetle(0xA3u, 0x01u, 0) == -EPERM, "0xA3 HiZ liste disi RED");
	CHK(kk_fcp_yaz_denetle(0xE1u, 0x00u, 0) == -EPERM, "0xE1 liste disi RED");

	/* 8) VBUS ADC formulu + durum etiketleri + HKADC ch5 izin */
	CHK(kk_fcp_vbus_adc_mv(1463) >= 4990 && kk_fcp_vbus_adc_mv(1463) <= 5010, "ADC 5V donusum");
	CHK(kk_fcp_vbus_adc_mv(2633) >= 8990 && kk_fcp_vbus_adc_mv(2633) <= 9010, "ADC 9V donusum");
	CHK(kk_fcp_vbus_adc_mv(4096) == -1, "ADC aralik disi -1");

	CHK(strcmp(kk_fcp_durum_etiket(KK_FCP_KAPALI_5V, false, false, false), "ADAPTOR_YOK") == 0, "etiket ADAPTOR_YOK");
	CHK(strcmp(kk_fcp_durum_etiket(KK_FCP_KAPALI_5V, true, false, false), "5V") == 0, "etiket 5V");
	CHK(strcmp(kk_fcp_durum_etiket(KK_FCP_KAPALI_5V, true, true, true), "FCP_9V_HAZIR") == 0, "etiket FCP_9V_HAZIR");
	CHK(strcmp(kk_fcp_durum_etiket(KK_FCP_AKTIF_9V, true, true, true), "9V") == 0, "etiket 9V");

	CHK(kk_m5a_hkadc_kanal_izin(KK_M5A_HKADC_CH_CHARGER) == 1, "HKADC ch5 (charger) izinli");
	CHK(kk_m5a_hkadc_kanal_izin(KK_M5A_HKADC_CH_PA0) == 1, "HKADC ch4 (pa0) izinli");
	CHK(kk_m5a_hkadc_kanal_izin(7) == 0, "HKADC ch7 liste disi RED");

	printf("test-fcp-g182: PASS=%d FAIL=%d\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}
