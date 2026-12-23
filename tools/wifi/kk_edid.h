/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G149 (MS-MICE E3): WFD v1.1 wfd_display_edid 128-bayt EDID 1.4 uretici.
 * - DTD #1 (tercih edilen): 2312x1080 @ 60.00 Hz (panelin tam yatay cozunurlugu, 145x68 mm).
 * - DTD #2 (yedek):         1280x720  @ 60.00 Hz (CEA-861 standart zamanlama).
 * - Monitor adi: "Kara Kutu", aralik sinirlari: 24-60 Hz / 15-90 kHz / 170 MHz.
 * - Tam VESA EDID 1.4 saglama toplami (byte 127: toplam mod 256 == 0).
 */
#ifndef KK_EDID_H
#define KK_EDID_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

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

static inline void kk_edid_2312x1080_uret(uint8_t edid[128])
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
	unsigned sum = 0;

	memset(edid, 0, 128);
	memcpy(edid, hdr, 8);
	/* Manufacturer "KKT" = ('K'-64)<<10 | ('K'-64)<<5 | ('T'-64) = 0x2d74 (big-endian) */
	edid[8] = 0x2d; edid[9] = 0x74;
	/* Product code 0x0149, Serial 1, Week 1, Year 2026 (2026 - 1990 = 36) */
	edid[10] = 0x49; edid[11] = 0x01;
	edid[12] = 0x01; edid[13] = 0x00; edid[14] = 0x00; edid[15] = 0x00;
	edid[16] = 1;
	edid[17] = 36;
	/* EDID 1.4 */
	edid[18] = 1; edid[19] = 4;
	/* Digital, 8-bit color, HDMI-a (0xa5), 15 cm x 7 cm (2.14:1 yatay), gamma 2.2 (120), RGB 4:4:4 + DTD1 preferred */
	edid[20] = 0xa5;
	edid[21] = 15;
	edid[22] = 7;
	edid[23] = 0x78;
	edid[24] = 0x0a;
	memcpy(edid + 25, srgb, 10);
	/* Established timings: yok */
	edid[35] = 0x00; edid[36] = 0x00; edid[37] = 0x00;
	/* Standard timings (8 x 2 bayt): kullanilmiyor (0x01 0x01) */
	for (int i = 38; i < 54; i++)
		edid[i] = 0x01;
	/* DTD #1 (54..71): 2312x1080 @ 60.00 Hz (HTotal=2472, VTotal=1111, PClk=164.78 MHz) */
	kk_edid_dtd_yaz(edid + 54, 16478u, 2312u, 160u, 1080u, 31u, 48u, 32u, 3u, 10u, 145u, 68u, 0x1eu);
	/* DTD #2 (72..89): 1280x720 @ 60.00 Hz (CEA-861: HTotal=1650, VTotal=750, PClk=74.25 MHz) */
	kk_edid_dtd_yaz(edid + 72, 7425u, 1280u, 370u, 720u, 30u, 110u, 40u, 5u, 5u, 145u, 68u, 0x1eu);
	memcpy(edid + 90, mon_ad, 18);
	memcpy(edid + 108, aralik, 18);
	edid[126] = 0; /* 0 extension blocks */
	for (int i = 0; i < 127; i++)
		sum += edid[i];
	edid[127] = (uint8_t)((256u - (sum & 0xffu)) & 0xffu);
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
