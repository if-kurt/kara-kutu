/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G150 (MS-MICE E3): WFD v1.1 wfd_display_edid 128-bayt EDID 1.4 uretici.
 * - B1 (tam ekran denemesi 2): panel oraninda 16'nin kati yerli modlar:
 *     * KK_EDID_AKICI  : 1536x720  @ 60.00 Hz (CVT-RB, PClk 75.40 MHz) + DTD2 1280x720@60
 *     * KK_EDID_KESKIN : 2304x1080 @ 30.00 Hz (CVT-RB, PClk 82.13 MHz) + DTD2 1280x720@60
 *     * KK_EDID_PANEL  : 2312x1080 @ 60.00 Hz (G149,   PClk 164.78 MHz) + DTD2 1280x720@60
 *     * KK_EDID_16X9   : 1920x1080 @ 60.00 Hz (CEA-861, PClk 148.50 MHz) + DTD2 1280x720@60
 * - B5 (olcek): hedef_ppi > 0 (or. 190 ppi -> Windows ~%200 olcek) ise fiziksel mm/cm
 *   secilen yerli cozunurluge gore otomatik hesaplanir; 0 ise gercek panel (145x68 mm).
 * - Tam VESA EDID 1.4 saglama toplami (byte 127: toplam mod 256 == 0).
 */
#ifndef KK_EDID_H
#define KK_EDID_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum kk_edid_profil {
	KK_EDID_YOK    = 0,
	KK_EDID_AKICI  = 1, /* 1536x720  @ 60 Hz (2.133:1, 16 kati) */
	KK_EDID_KESKIN = 2, /* 2304x1080 @ 30 Hz (2.133:1, 16 kati) */
	KK_EDID_PANEL  = 3, /* 2312x1080 @ 60 Hz (G149) */
	KK_EDID_16X9   = 4, /* 1920x1080 @ 60 Hz (yalniz B5 olcek testi icin) */
	KK_EDID_B1B    = 5, /* G152-A B1b: tercihli bayraksiz, ek modlar 1920x896 + 1536x720 */
};

struct kk_edid_bilgi {
	uint32_t w;
	uint32_t h;
	uint32_t hz;
	uint32_t hmm;
	uint32_t vmm;
	uint32_t hcm;
	uint32_t vcm;
	uint32_t ppi;
};

static inline void kk_edid_dtd_yaz(uint8_t *d,
				   uint32_t pclk_10khz,
				   uint32_t hact, uint32_t hblank,
				   uint32_t vact, uint32_t vblank,
				   uint32_t hfp, uint32_t hsw,
				   uint32_t vfp, uint32_t vsw,
				   uint32_t hmm, uint32_t vmm,
				   uint8_t flags)
{
	d[0] = (uint8_t)(pclk_10khz & 0xffu);
	d[1] = (uint8_t)((pclk_10khz >> 8) & 0xffu);
	d[2] = (uint8_t)(hact & 0xffu);
	d[3] = (uint8_t)(hblank & 0xffu);
	d[4] = (uint8_t)(((hact >> 8) & 0x0fu) << 4 | ((hblank >> 8) & 0x0fu));
	d[5] = (uint8_t)(vact & 0xffu);
	d[6] = (uint8_t)(vblank & 0xffu);
	d[7] = (uint8_t)(((vact >> 8) & 0x0fu) << 4 | ((vblank >> 8) & 0x0fu));
	d[8] = (uint8_t)(hfp & 0xffu);
	d[9] = (uint8_t)(hsw & 0xffu);
	d[10] = (uint8_t)(((vfp & 0x0fu) << 4) | (vsw & 0x0fu));
	d[11] = (uint8_t)((((hfp >> 8) & 0x03u) << 6) | (((hsw >> 8) & 0x03u) << 4) |
			  (((vfp >> 4) & 0x03u) << 2) | ((vsw >> 4) & 0x03u));
	d[12] = (uint8_t)(hmm & 0xffu);
	d[13] = (uint8_t)(vmm & 0xffu);
	d[14] = (uint8_t)((((hmm >> 8) & 0x0fu) << 4) | ((vmm >> 8) & 0x0fu));
	d[15] = 0; /* H border */
	d[16] = 0; /* V border */
	d[17] = flags;
}

static inline void kk_edid_uret(uint8_t edid[128], enum kk_edid_profil profil,
				uint32_t hedef_ppi, struct kk_edid_bilgi *bilgi)
{
	static const uint8_t hdr[8] = { 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
	static const uint8_t srgb[10] = { 0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54 };
	static const uint8_t mon_ad[18] = {
		0x00, 0x00, 0x00, 0xfc, 0x00,
		'K', 'a', 'r', 'a', ' ', 'K', 'u', 't', 'u', '\n', ' ', ' ', ' '
	};
	static const uint8_t aralik[18] = {
		0x00, 0x00, 0x00, 0xfd, 0x00,
		24, 60,   /* V: 24..60 Hz */
		15, 90,   /* H: 15..90 kHz */
		17,       /* Max Pixel Clock: 170 MHz (17 * 10 MHz) */
		0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20
	};
	uint32_t pclk, hact, hblk, vact, vblk, hfp, hsw, vfp, vsw, hz;
	uint32_t hmm, vmm, hcm, vcm;
	unsigned sum = 0;

	if (profil == KK_EDID_AKICI) {
		/* 1536x720 @ 60.00 Hz (CVT-RB: HTotal=1696, VTotal=741, PClk=75.40 MHz) */
		pclk = 7540u; hact = 1536u; hblk = 160u; vact = 720u; vblk = 21u;
		hfp = 48u; hsw = 32u; vfp = 3u; vsw = 5u; hz = 60u;
	} else if (profil == KK_EDID_KESKIN) {
		/* 2304x1080 @ 30.00 Hz (CVT-RB: HTotal=2464, VTotal=1111, PClk=82.13 MHz) */
		pclk = 8213u; hact = 2304u; hblk = 160u; vact = 1080u; vblk = 31u;
		hfp = 48u; hsw = 32u; vfp = 3u; vsw = 10u; hz = 30u;
	} else if (profil == KK_EDID_16X9) {
		/* 1920x1080 @ 60.00 Hz (CEA-861: HTotal=2200, VTotal=1125, PClk=148.50 MHz) */
		pclk = 14850u; hact = 1920u; hblk = 280u; vact = 1080u; vblk = 45u;
		hfp = 88u; hsw = 44u; vfp = 4u; vsw = 5u; hz = 60u;
	} else if (profil == KK_EDID_B1B) {
		/* B1b: DTD1 1280x720@60, DTD2 1920x896@60, DTD3 1536x720@60; tercihli bayrak KAPALI */
		pclk = 7425u; hact = 1280u; hblk = 370u; vact = 720u; vblk = 30u;
		hfp = 110u; hsw = 40u; vfp = 5u; vsw = 5u; hz = 60u;
	} else {
		/* KK_EDID_PANEL: 2312x1080 @ 60.00 Hz (HTotal=2472, VTotal=1111, PClk=164.78 MHz) */
		pclk = 16478u; hact = 2312u; hblk = 160u; vact = 1080u; vblk = 31u;
		hfp = 48u; hsw = 32u; vfp = 3u; vsw = 10u; hz = 60u;
	}

	if (hedef_ppi >= 50u && hedef_ppi <= 600u) {
		/* mm = round(px * 25.4 / hedef_ppi) = (px * 254 + 5 * ppi) / (10 * ppi) */
		hmm = (hact * 254u + 5u * hedef_ppi) / (10u * hedef_ppi);
		vmm = (vact * 254u + 5u * hedef_ppi) / (10u * hedef_ppi);
		if (hmm < 50u) hmm = 50u;
		if (hmm > 2550u) hmm = 2550u;
		if (vmm < 50u) vmm = 50u;
		if (vmm > 2550u) vmm = 2550u;
		hcm = (hmm + 5u) / 10u;
		vcm = (vmm + 5u) / 10u;
		if (hcm < 1u) hcm = 1u;
		if (hcm > 255u) hcm = 255u;
		if (vcm < 1u) vcm = 1u;
		if (vcm > 255u) vcm = 255u;
	} else {
		/* Gercek panel boyutu: 145x68 mm (15x7 cm) */
		hmm = 145u; vmm = 68u;
		hcm = 15u; vcm = 7u;
	}

	memset(edid, 0, 128);
	memcpy(edid, hdr, 8);
	/* Manufacturer "KKT" = ('K'-64)<<10 | ('K'-64)<<5 | ('T'-64) = 0x2d74 (big-endian) */
	edid[8] = 0x2d; edid[9] = 0x74;
	/* Product code 0x0150, Serial 1, Week 1, Year 2026 (2026 - 1990 = 36) */
	edid[10] = 0x50; edid[11] = 0x01;
	edid[12] = 0x01; edid[13] = 0x00; edid[14] = 0x00; edid[15] = 0x00;
	edid[16] = 1;
	edid[17] = 36;
	/* EDID 1.4 */
	edid[18] = 1; edid[19] = 4;
	/* Digital, 8-bit color, HDMI-a (0xa5), hcm x vcm, gamma 2.2 (120), RGB 4:4:4; B1b'de preferred bayragi 0 */
	edid[20] = 0xa5;
	edid[21] = (uint8_t)hcm;
	edid[22] = (uint8_t)vcm;
	edid[23] = 0x78;
	edid[24] = (profil == KK_EDID_B1B) ? 0x08u : 0x0au;
	memcpy(edid + 25, srgb, 10);
	/* Established timings: yok */
	edid[35] = 0x00; edid[36] = 0x00; edid[37] = 0x00;
	/* Standard timings (8 x 2 bayt): kullanilmiyor (0x01 0x01) */
	for (int i = 38; i < 54; i++)
		edid[i] = 0x01;
	if (profil == KK_EDID_B1B) {
		/* DTD #1 (54..71): 1280x720@60 (CEA-861) */
		kk_edid_dtd_yaz(edid + 54, 7425u, 1280u, 370u, 720u, 30u, 110u, 40u, 5u, 5u, hmm, vmm, 0x1eu);
		/* DTD #2 (72..89): 1920x896@60 (CVT-RB: HTotal=2080, VTotal=924, PClk=115.32 MHz) */
		kk_edid_dtd_yaz(edid + 72, 11532u, 1920u, 160u, 896u, 28u, 48u, 32u, 3u, 6u, hmm, vmm, 0x1eu);
		/* DTD #3 (90..107): 1536x720@60 (CVT-RB: HTotal=1696, VTotal=741, PClk=75.40 MHz) */
		kk_edid_dtd_yaz(edid + 90, 7540u, 1536u, 160u, 720u, 21u, 48u, 32u, 3u, 5u, hmm, vmm, 0x1eu);
		memcpy(edid + 108, mon_ad, 18);
	} else {
		/* DTD #1 (54..71): secilen yerli mod */
		kk_edid_dtd_yaz(edid + 54, pclk, hact, hblk, vact, vblk, hfp, hsw, vfp, vsw, hmm, vmm, 0x1eu);
		/* DTD #2 (72..89): 1280x720 @ 60.00 Hz (CEA-861 yedek) */
		kk_edid_dtd_yaz(edid + 72, 7425u, 1280u, 370u, 720u, 30u, 110u, 40u, 5u, 5u, hmm, vmm, 0x1eu);
		memcpy(edid + 90, mon_ad, 18);
		memcpy(edid + 108, aralik, 18);
	}
	edid[126] = 0; /* 0 extension blocks */
	for (int i = 0; i < 127; i++)
		sum += edid[i];
	edid[127] = (uint8_t)((256u - (sum & 0xffu)) & 0xffu);

	if (bilgi) {
		bilgi->w = hact;
		bilgi->h = vact;
		bilgi->hz = hz;
		bilgi->hmm = hmm;
		bilgi->vmm = vmm;
		bilgi->hcm = hcm;
		bilgi->vcm = vcm;
		bilgi->ppi = hmm ? (uint32_t)((hact * 254u + hmm * 5u) / (hmm * 10u)) : 0u;
	}
}

static inline void kk_edid_2312x1080_uret(uint8_t edid[128])
{
	kk_edid_uret(edid, KK_EDID_PANEL, 0u, NULL);
}

static inline void kk_edid_hex_yaz(const uint8_t edid[128], char out[257])
{
	static const char hex[] = "0123456789abcdef";
	for (int i = 0; i < 128; i++) {
		out[i * 2] = hex[(edid[i] >> 4) & 0x0fu];
		out[i * 2 + 1] = hex[edid[i] & 0x0fu];
	}
	out[256] = '\0';
}

#endif /* KK_EDID_H */
