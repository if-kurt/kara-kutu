#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include "kk-pn553-karar.h"

static int ok = 0, hata = 0;
#define K(c, ad) do { if (c) ok++; else { hata++; fprintf(stderr, "HATA: %s\n", ad); } } while (0)

int main(void)
{
	/* 1. MMIO whitelist */
	K(kk_nfc_mmio_izinli(KK_NFC_B_CRG, KK_NFC_CRG_PEREN1, KK_NFC_CRG_G6_BIT), "CRG pclk_gpio6 izinli");
	K(!kk_nfc_mmio_izinli(KK_NFC_B_CRG, KK_NFC_CRG_PEREN1, BIT(7)), "CRG baska bit yasak");
	K(!kk_nfc_mmio_izinli(KK_NFC_B_CRG, 0x020, KK_NFC_CRG_G6_BIT), "CRG baska ofset yasak");

	K(kk_nfc_mmio_izinli(KK_NFC_B_SCTRL, KK_NFC_SC_EN0, KK_NFC_SC_CLKOUT0_BIT), "SCTRL clk_out0 en izinli");
	K(kk_nfc_mmio_izinli(KK_NFC_B_SCTRL, KK_NFC_SC_DIS0, KK_NFC_SC_CLKOUT0_BIT), "SCTRL clk_out0 dis izinli");
	K(!kk_nfc_mmio_izinli(KK_NFC_B_SCTRL, KK_NFC_SC_EN0, BIT(25)), "SCTRL baska bit yasak");
	K(!kk_nfc_mmio_izinli(KK_NFC_B_SCTRL, 0x43c, 1), "SCTRL 0x43c yasak");

	K(kk_nfc_mmio_izinli(KK_NFC_B_G6, KK_NFC_PL_DATA(3), 0), "G6 VEN=0 izinli");
	K(kk_nfc_mmio_izinli(KK_NFC_B_G6, KK_NFC_PL_DATA(3), BIT(3)), "G6 VEN=1 izinli");
	K(!kk_nfc_mmio_izinli(KK_NFC_B_G6, KK_NFC_PL_DATA(3), BIT(2)), "G6 baska pin yasak");
	K(!kk_nfc_mmio_izinli(KK_NFC_B_G6, KK_NFC_PL_DATA(4), BIT(4)), "G6 baska data ofs yasak");
	K(kk_nfc_mmio_izinli(KK_NFC_B_G6, KK_NFC_PL_DIR, 0x08), "G6 DIR 8-bit izinli");
	K(!kk_nfc_mmio_izinli(KK_NFC_B_G6, KK_NFC_PL_DIR, 0x100), "G6 DIR >0xff yasak");

	K(kk_nfc_mmio_izinli(KK_NFC_B_G18, KK_NFC_PL_IE, 0x09), "G18 IE izinli");
	K(kk_nfc_mmio_izinli(KK_NFC_B_G18, KK_NFC_PL_IC, BIT(3)), "G18 IC pin3 izinli");
	K(!kk_nfc_mmio_izinli(KK_NFC_B_G18, KK_NFC_PL_IC, BIT(0)), "G18 IC VolUp pin0 yasak");

	/* DLOAD bank (gpio28): ZERO permitted writes */
	for (u32 ofs = 0; ofs <= 0x420; ofs += 4) {
		K(!kk_nfc_mmio_izinli(KK_NFC_B_G28, ofs, 0), "G28 DLOAD yazma yasak (0)");
		K(!kk_nfc_mmio_izinli(KK_NFC_B_G28, ofs, BIT(4)), "G28 DLOAD yazma yasak (bit4)");
		if (hata) break;
	}

	/* 2. IOCTL power */
	K(kk_nfc_pwr_arg_ok(0) == 0, "SET_PWR 0 izinli");
	K(kk_nfc_pwr_arg_ok(1) == 0, "SET_PWR 1 izinli");
	K(kk_nfc_pwr_arg_ok(2) == -EPERM, "SET_PWR 2 (DLOAD) RED");
	K(kk_nfc_pwr_arg_ok(99) == -EPERM, "SET_PWR 99 RED");

	/* 3. NCI TX firewall */
	const u8 core_reset[] = { 0x20, 0x00, 0x01, 0x01 };
	const u8 core_init[]  = { 0x20, 0x01, 0x02, 0x00, 0x00 };
	const u8 rf_disc[]    = { 0x21, 0x03, 0x03, 0x01, 0x00, 0x01 };
	const u8 rf_data[]    = { 0x00, 0x00, 0x02, 0x30, 0x00 };
	const u8 nxp_ext[]    = { 0x2F, 0x02, 0x00 };
	const u8 nxp_stby[]   = { 0x2F, 0x00, 0x01, 0x00 };

	K(kk_nfc_nci_tx_izinli(core_reset, sizeof(core_reset)) == 0, "CORE_RESET izinli");
	K(kk_nfc_nci_tx_izinli(core_init, sizeof(core_init)) == 0, "CORE_INIT izinli");
	K(kk_nfc_nci_tx_izinli(rf_disc, sizeof(rf_disc)) == 0, "RF_DISCOVER izinli");
	K(kk_nfc_nci_tx_izinli(rf_data, sizeof(rf_data)) == 0, "RF DATA Conn0 izinli");
	K(kk_nfc_nci_tx_izinli(nxp_ext, sizeof(nxp_ext)) == 0, "NXP_ACT_PROP_EXTN izinli");
	K(kk_nfc_nci_tx_izinli(nxp_stby, sizeof(nxp_stby)) == 0, "NXP_STANDBY izinli");

	/* HISEE / eSE / NFCEE blocks */
	const u8 nfcee_disc[] = { 0x22, 0x00, 0x01, 0x01 };
	const u8 nfcee_mode[] = { 0x22, 0x01, 0x02, 0xC0, 0x01 };
	const u8 nfcee_conn[] = { 0x20, 0x04, 0x02, 0x03, 0x00 };
	const u8 nfcee_data[] = { 0x01, 0x00, 0x02, 0x00, 0xA4 };
	const u8 nxp_ese[]    = { 0x2F, 0x15, 0x01, 0x01 };
	const u8 nxp_dload[]  = { 0x2F, 0x3E, 0x01, 0x01 };

	K(kk_nfc_nci_tx_izinli(nfcee_disc, sizeof(nfcee_disc)) == -EPERM, "NFCEE_DISCOVER RED");
	K(kk_nfc_nci_tx_izinli(nfcee_mode, sizeof(nfcee_mode)) == -EPERM, "NFCEE_MODE_SET RED");
	K(kk_nfc_nci_tx_izinli(nfcee_conn, sizeof(nfcee_conn)) == -EPERM, "CORE_CONN_CREATE NFCEE RED");
	K(kk_nfc_nci_tx_izinli(nfcee_data, sizeof(nfcee_data)) == -EPERM, "DATA ConnID!=0 RED");
	K(kk_nfc_nci_tx_izinli(nxp_ese, sizeof(nxp_ese)) == -EPERM, "NXP prop eSE RED");
	K(kk_nfc_nci_tx_izinli(nxp_dload, sizeof(nxp_dload)) == -EPERM, "NXP prop DLOAD RED");

	/* Listen routing: DH (0x00) allowed, eSE (0xC0 / 0x02) blocked */
	const u8 rt_dh[]  = { 0x21, 0x01, 0x07, 0x00, 0x01, 0x01, 0x03, 0x00, 0x01, 0x04 };
	const u8 rt_ese[] = { 0x21, 0x01, 0x07, 0x00, 0x01, 0x01, 0x03, 0xC0, 0x01, 0x04 };
	const u8 rt_bad[] = { 0x21, 0x01, 0x04, 0x00, 0x01, 0x01, 0x05 };

	K(kk_nfc_nci_tx_izinli(rt_dh, sizeof(rt_dh)) == 0, "RF_ROUTING DH izinli");
	K(kk_nfc_nci_tx_izinli(rt_ese, sizeof(rt_ese)) == -EPERM, "RF_ROUTING eSE(0xC0) RED");
	K(kk_nfc_nci_tx_izinli(rt_bad, sizeof(rt_bad)) == -EINVAL, "RF_ROUTING bozuk uzunluk EINVAL");

	/* Malformed framing */
	const u8 short_pkt[] = { 0x20, 0x00 };
	const u8 wrong_len[] = { 0x20, 0x00, 0x05, 0x01 };
	K(kk_nfc_nci_tx_izinli(short_pkt, sizeof(short_pkt)) == -EINVAL, "kisa paket EINVAL");
	K(kk_nfc_nci_tx_izinli(wrong_len, sizeof(wrong_len)) == -EINVAL, "uyumsuz uzunluk EINVAL");

	printf("PN553-KARAR BIRIM TESTI: %d/%d gecti (hata=%d)\n", ok, ok + hata, hata);
	return hata ? 1 : 0;
}
