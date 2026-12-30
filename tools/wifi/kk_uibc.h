/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G159 (G146 + G154 + G156 + G159-A/D): Wi-Fi Display v1.1 UIBC (User Input Back Channel).
 * - A2 duzeltmesi: WFD UIBC HIDC tek yonlu TCP akisidir ve Feature Report (GET_REPORT) tasimaz.
 *   Touch Screen descriptor'undan Feature Report ID 2 (Contact Count Maximum) cikarildi ve
 *   SingleTouch/USB (5 B Feature'suz) + MultiTouch/USB (Feature'suz) + Keyboard/USB destegi eklendi.
 * - A3 3 secilebilir yol:
 *     1 (--uibc / dokun):       HIDC Touch (SingleTouch/USB + MultiTouch/USB + Keyboard/USB)
 *     3 (--uibc-fare / fare):   HIDC Mouse/USB Absolute Pointer + Keyboard/USB (Feature Report gerektirmez)
 *     4 (--uibc-genel / genel): WFD GENERIC (SingleTouch, MultiTouch, Mouse, Keyboard)
 *     2 (--uibc-tam):           GENERIC + HIDC tam ilan (tanilama/uyumluluk)
 * - D: Sag yan panel kisayollari icin HIDC Boot Keyboard + GENERIC KeyDown/KeyUp gonderimi.
 * - Kural 22: koordinat, IP veya kimlik gunluge basilmaz; yalniz sayaclar ve M4 yetenek satiri tutulur.
 */
#ifndef KK_UIBC_H
#define KK_UIBC_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <linux/input.h>

#define KK_UIBC_MAX_SLOT	5
#define KK_UIBC_TIP_DOWN	0x00u
#define KK_UIBC_TIP_UP		0x01u
#define KK_UIBC_TIP_MOVE	0x02u
#define KK_UIBC_TIP_KEY_DOWN	0x03u
#define KK_UIBC_TIP_KEY_UP	0x04u

#define KK_UIBC_CAT_GENERIC	0u
#define KK_UIBC_CAT_HIDC	1u
#define KK_UIBC_HIDC_PATH_USB	1u
#define KK_UIBC_HIDC_TIP_KBD	0u	/* Keyboard */
#define KK_UIBC_HIDC_TIP_MOUSE	1u	/* Mouse (Absolute Pointer) */
#define KK_UIBC_HIDC_TIP_ST	3u	/* SingleTouch */
#define KK_UIBC_HIDC_TIP_MT	4u	/* MultiTouch */
#define KK_UIBC_HIDC_USG_RPT	0u	/* HID Input Report */
#define KK_UIBC_HIDC_USG_DESC	1u	/* HID Report Descriptor */

struct kk_uibc_nokta {
	uint8_t id;
	uint16_t x;
	uint16_t y;
};

struct kk_uibc_slot {
	int aktif;
	int onceki_aktif;
	int degisti;
	int raw_x;
	int raw_y;
};

struct kk_uibc_durum {
	int istendi;		/* 0=kapali, 1=dokun(HIDC), 2=tam, 3=fare(HIDC), 4=genel(GENERIC) */
	int etkin;		/* RTSP wfd_uibc_setting: enable */
	int multitouch;		/* M4'te MultiTouch onaylandi */
	int hidc;		/* M4'te HIDC secildi */
	int hidc_fare;		/* 1=HIDC Mouse/USB Absolute Pointer kipi */
	int hidc_mouse_var;	/* G186-D4: M4'te Mouse/USB onaylandi */
	int hidc_kbd;		/* M4'te Keyboard/USB onaylandi */
	int hidc_desc_gitti;	/* Touch/Mouse HIDC Report Descriptor gonderildi */
	int hidc_kbd_desc_gitti;/* Keyboard+Consumer HIDC Report Descriptor gonderildi */
	int hidc_mouse_desc_gitti;/* G186-D4: Mouse (Abs+Rel) HIDC Report Descriptor gonderildi */
	unsigned port;		/* Windows TCP UIBC portu */
	uint16_t scan_time;	/* 100 us birimi */
	uint64_t t0_us;

	int tcp_fd;
	int baglaniyor;
	int ev_fd;

	int aktif_slot;
	struct kk_uibc_slot sl[KK_UIBC_MAX_SLOT];

	char m4_ham[256];	/* G159-A1/A4: Windows M4 wfd_uibc_capability ham satiri (yalniz ASCII yetenek) */
	char m14_durum[16];	/* "yok" | "enable" | "disable" */

	unsigned long tx_down;
	unsigned long tx_move;
	unsigned long tx_up;
	unsigned long tx_key;
	unsigned long tx_media;
	unsigned long tx_mouse;
	unsigned long kenar_red;
	unsigned long tx_hata;
};

static inline const char *kk_uibc_kip_ad(int istendi)
{
	if (istendi == 1) return "dokun";
	if (istendi == 2) return "tam";
	if (istendi == 3) return "fare";
	return "kapali";
}

static inline void kk_uibc_sifirla(struct kk_uibc_durum *u)
{
	u->etkin = 0;
	u->multitouch = 0;
	u->hidc = 0;
	u->hidc_fare = 0;
	u->hidc_mouse_var = 0;
	u->hidc_kbd = 0;
	u->hidc_desc_gitti = 0;
	u->hidc_kbd_desc_gitti = 0;
	u->hidc_mouse_desc_gitti = 0;
	u->port = 0;
	u->scan_time = 0;
	u->t0_us = 0;
	u->baglaniyor = 0;
	u->aktif_slot = 0;
	u->m4_ham[0] = '\0';
	snprintf(u->m14_durum, sizeof(u->m14_durum), "yok");
	memset(u->sl, 0, sizeof(u->sl));
}

/* M3 yaniti:
 * 1 (dokun): HIDC SingleTouch/USB + MultiTouch/USB + Keyboard/USB
 * 2 (tam):   GENERIC + HIDC tam
 * 3 (fare):  HIDC Mouse/USB + Keyboard/USB
 * 4 (genel): WFD GENERIC (SingleTouch, MultiTouch, Mouse, Keyboard)
 */
static inline const char *kk_uibc_m3_satir(int uibc_acik)
{
	if (!uibc_acik)
		return "wfd_uibc_capability: none\r\n";
	if (uibc_acik == 3)
		return "wfd_uibc_capability: input_category_list=HIDC; generic_cap_list=none; hidc_cap_list=Mouse/USB, Keyboard/USB; port=none\r\n";
	if (uibc_acik == 2)
		return "wfd_uibc_capability: input_category_list=HIDC; generic_cap_list=none; hidc_cap_list=Keyboard/USB, Mouse/USB, SingleTouch/USB, MultiTouch/USB; port=none\r\n";
	return "wfd_uibc_capability: input_category_list=HIDC; generic_cap_list=none; hidc_cap_list=SingleTouch/USB, MultiTouch/USB, Keyboard/USB, Mouse/USB; port=none\r\n";
}

/* M4/M14 SET_PARAMETER satirindan port, HIDC, MultiTouch, Mouse ve Keyboard secimini ayristir */
static inline void kk_uibc_cap_coz(struct kk_uibc_durum *u, const char *val)
{
	const char *p;
	size_t o = 0;

	if (!u || !val)
		return;
	for (size_t i = 0; val[i] && o + 1 < sizeof(u->m4_ham); i++) {
		char ch = val[i];
		if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
		    ch == '=' || ch == ';' || ch == ',' || ch == '/' || ch == '_' || ch == '-' || ch == ' ')
			u->m4_ham[o++] = ch;
	}
	u->m4_ham[o] = '\0';

	u->multitouch = strstr(val, "MultiTouch") ? 1 : 0;
	if (strstr(val, "HIDC") && !strstr(val, "hidc_cap_list=none"))
		u->hidc = 1;
	else if (strstr(val, "input_category_list=HIDC"))
		u->hidc = 1;
	else
		u->hidc = 0;

	u->hidc_kbd = (u->hidc && strstr(val, "Keyboard/USB")) ? 1 : 0;
	u->hidc_mouse_var = (u->hidc && strstr(val, "Mouse/USB")) ? 1 : 0;
	if (u->istendi == 3 || (u->hidc && strstr(val, "Mouse/USB") &&
				!strstr(val, "MultiTouch") && !strstr(val, "SingleTouch")))
		u->hidc_fare = 1;
	else
		u->hidc_fare = 0;

	p = strstr(val, "port=");
	if (p) {
		unsigned pv = 0;
		p += 5;
		while (*p >= '0' && *p <= '9') {
			pv = pv * 10u + (unsigned)(*p - '0');
			p++;
		}
		if (pv > 0 && pv < 65536u)
			u->port = pv;
	}
}

/* Ekran dokunus koordinatini (tx, ty) kirpma dikdortgeni (src_x0, src_y0, src_cw, src_ch)
 * icindeki video koordinatina (vx, vy) esle. Siyah kenardaysa 0, video icindeyse 1 doner.
 */
static inline int kk_uibc_esle_bolge(int tx, int ty, int yatay,
				     uint32_t ox, uint32_t oy, uint32_t out_w, uint32_t out_h,
				     uint32_t src_x0, uint32_t src_y0, uint32_t src_cw, uint32_t src_ch,
				     int vid_w, int vid_h, uint16_t *vx, uint16_t *vy)
{
	uint32_t rx, ry;
	uint32_t x, y;

	if (!out_w || !out_h || vid_w <= 0 || vid_h <= 0)
		return 0;
	if (src_cw == 0 || src_ch == 0) {
		src_x0 = 0; src_y0 = 0;
		src_cw = (uint32_t)vid_w; src_ch = (uint32_t)vid_h;
	}
	if (tx < (int)ox || tx >= (int)(ox + out_w) || ty < (int)oy || ty >= (int)(oy + out_h))
		return 0;
	rx = (uint32_t)(tx - (int)ox);
	ry = (uint32_t)(ty - (int)oy);
	if (yatay == 1) {
		x = src_x0 + (uint32_t)(((uint64_t)ry * src_cw) / out_h);
		y = (src_y0 + src_ch - 1u) - (uint32_t)(((uint64_t)rx * src_ch) / out_w);
	} else if (yatay == 2) {
		x = (src_x0 + src_cw - 1u) - (uint32_t)(((uint64_t)ry * src_cw) / out_h);
		y = src_y0 + (uint32_t)(((uint64_t)rx * src_ch) / out_w);
	} else {
		x = src_x0 + (uint32_t)(((uint64_t)rx * src_cw) / out_w);
		y = src_y0 + (uint32_t)(((uint64_t)ry * src_ch) / out_h);
	}
	if (x >= (uint32_t)vid_w) x = (uint32_t)(vid_w - 1);
	if (y >= (uint32_t)vid_h) y = (uint32_t)(vid_h - 1);
	*vx = (uint16_t)x;
	*vy = (uint16_t)y;
	return 1;
}

static inline int kk_uibc_esle(int tx, int ty, int yatay,
			       uint32_t ox, uint32_t oy, uint32_t out_w, uint32_t out_h,
			       int vid_w, int vid_h, uint16_t *vx, uint16_t *vy)
{
	return kk_uibc_esle_bolge(tx, ty, yatay, ox, oy, out_w, out_h,
				  0u, 0u, (uint32_t)vid_w, (uint32_t)vid_h,
				  vid_w, vid_h, vx, vy);
}

/* WFD v1.1 Bolum 4.11.2 GENERIC UIBC dokunma paketi (Big-Endian). */
static inline size_t kk_uibc_paket_uret(uint8_t *out, size_t max_out, uint8_t tip,
					const struct kk_uibc_nokta *pts, unsigned n_ptr)
{
	size_t body_len, total_len, off;

	if (!out || !pts || n_ptr == 0 || n_ptr > KK_UIBC_MAX_SLOT)
		return 0;
	body_len = 1u + 5u * (size_t)n_ptr;
	total_len = 4u + 3u + body_len;
	if (total_len > max_out)
		return 0;

	out[0] = 0x00u;
	out[1] = 0x00u;
	out[2] = (uint8_t)((total_len >> 8) & 0xffu);
	out[3] = (uint8_t)(total_len & 0xffu);

	out[4] = tip;
	out[5] = (uint8_t)((body_len >> 8) & 0xffu);
	out[6] = (uint8_t)(body_len & 0xffu);
	out[7] = (uint8_t)n_ptr;

	off = 8u;
	for (unsigned i = 0; i < n_ptr; i++) {
		out[off++] = pts[i].id;
		out[off++] = (uint8_t)((pts[i].x >> 8) & 0xffu);
		out[off++] = (uint8_t)(pts[i].x & 0xffu);
		out[off++] = (uint8_t)((pts[i].y >> 8) & 0xffu);
		out[off++] = (uint8_t)(pts[i].y & 0xffu);
	}
	return total_len;
}

/* WFD v1.1 Bolum 4.11.2 GENERIC KeyDown (0x03) / KeyUp (0x04) paketi (5B govde: rsv(1B)+k1(2B)+k2(2B)) */
static inline size_t kk_uibc_genel_tus_paket(uint8_t *out, size_t max_out, uint8_t tip,
					     uint16_t kod1, uint16_t kod2)
{
	size_t total = 4u + 3u + 5u;
	if (!out || max_out < total)
		return 0;
	out[0] = 0x00u;
	out[1] = KK_UIBC_CAT_GENERIC;
	out[2] = (uint8_t)((total >> 8) & 0xffu);
	out[3] = (uint8_t)(total & 0xffu);
	out[4] = tip;
	out[5] = 0x00u;
	out[6] = 0x05u;
	out[7] = 0x00u; /* reserved */
	out[8] = (uint8_t)((kod1 >> 8) & 0xffu);
	out[9] = (uint8_t)(kod1 & 0xffu);
	out[10] = (uint8_t)((kod2 >> 8) & 0xffu);
	out[11] = (uint8_t)(kod2 & 0xffu);
	return total;
}

/* Feature Report'suz (tek yonlu WFD HIDC uyumlu) USB HID SingleTouch (5 B: flags + X + Y) */
static const uint8_t kk_uibc_hid_st_desc[] = {
	0x05, 0x0d,        /* Usage Page (Digitizers) */
	0x09, 0x04,        /* Usage (Touch Screen) */
	0xa1, 0x01,        /* Collection (Application) */
	0x09, 0x22,        /*   Usage (Finger) */
	0xa1, 0x02,        /*   Collection (Logical) */
	0x09, 0x42,        /*     Usage (Tip Switch) */
	0x09, 0x32,        /*     Usage (In Range) */
	0x15, 0x00,        /*     Logical Minimum (0) */
	0x25, 0x01,        /*     Logical Maximum (1) */
	0x75, 0x01,        /*     Report Size (1) */
	0x95, 0x02,        /*     Report Count (2) */
	0x81, 0x02,        /*     Input (Data,Var,Abs) */
	0x95, 0x06,        /*     Report Count (6) pad */
	0x81, 0x03,        /*     Input (Const,Var,Abs) */
	0x05, 0x01,        /*     Usage Page (Generic Desktop) */
	0x09, 0x30,        /*     Usage (X) */
	0x09, 0x31,        /*     Usage (Y) */
	0x15, 0x00,        /*     Logical Minimum (0) */
	0x26, 0xff, 0x7f,  /*     Logical Maximum (32767) */
	0x35, 0x00,        /*     Physical Minimum (0) */
	0x46, 0xff, 0x7f,  /*     Physical Maximum (32767) */
	0x75, 0x10,        /*     Report Size (16) */
	0x95, 0x02,        /*     Report Count (2) */
	0x81, 0x02,        /*     Input (Data,Var,Abs) */
	0xc0,              /*   End Collection */
	0xc0               /* End Collection */
};

/* Feature Report'suz USB HID MultiTouch (5 parmak, Report ID 1 toplam 34 B;
 * G159-A2: Feature Report ID 2 cikarildi — WFD HIDC GET_REPORT tasimadigi icin) */
#define KK_HID_FINGER_DESC \
	0x05, 0x0d,              /* Usage Page (Digitizers) */ \
	0x09, 0x22,              /* Usage (Finger) */ \
	0xa1, 0x02,              /* Collection (Logical) */ \
	0x09, 0x47,              /*   Usage (Confidence) */ \
	0x09, 0x42,              /*   Usage (Tip Switch) */ \
	0x09, 0x32,              /*   Usage (In Range) */ \
	0x15, 0x00,              /*   Logical Minimum (0) */ \
	0x25, 0x01,              /*   Logical Maximum (1) */ \
	0x75, 0x01,              /*   Report Size (1) */ \
	0x95, 0x03,              /*   Report Count (3) */ \
	0x81, 0x02,              /*   Input (Data,Var,Abs) */ \
	0x95, 0x05,              /*   Report Count (5) padding */ \
	0x81, 0x03,              /*   Input (Const,Var,Abs) */ \
	0x75, 0x08,              /*   Report Size (8) */ \
	0x95, 0x01,              /*   Report Count (1) */ \
	0x09, 0x51,              /*   Usage (Contact Identifier) */ \
	0x25, 0x7f,              /*   Logical Maximum (127) */ \
	0x81, 0x02,              /*   Input (Data,Var,Abs) */ \
	0x05, 0x01,              /*   Usage Page (Generic Desktop) */ \
	0x15, 0x00,              /*   Logical Minimum (0) */ \
	0x26, 0xff, 0x7f,        /*   Logical Maximum (32767) */ \
	0x35, 0x00,              /*   Physical Minimum (0) */ \
	0x55, 0x0e,              /*   Unit Exponent (-2: 0.1 mm) */ \
	0x65, 0x11,              /*   Unit (SI Lin: cm) */ \
	0x75, 0x10,              /*   Report Size (16) */ \
	0x95, 0x01,              /*   Report Count (1) */ \
	0x46, 0x0a, 0x0a,        /*   Physical Maximum (2570 = 257.0 mm) */ \
	0x09, 0x30,              /*   Usage (X) */ \
	0x81, 0x02,              /*   Input (Data,Var,Abs) */ \
	0x46, 0xa0, 0x05,        /*   Physical Maximum (1440 = 144.0 mm) */ \
	0x09, 0x31,              /*   Usage (Y) */ \
	0x81, 0x02,              /*   Input (Data,Var,Abs) */ \
	0x55, 0x00, 0x65, 0x00,  /*   Unit reset */ \
	0xc0                     /* End Collection */

static const uint8_t kk_uibc_hid_mt_desc[] = {
	0x05, 0x0d,        /* Usage Page (Digitizers) */
	0x09, 0x04,        /* Usage (Touch Screen) */
	0xa1, 0x01,        /* Collection (Application) */
	0x85, 0x01,        /*   Report ID (1) */
	KK_HID_FINGER_DESC,
	KK_HID_FINGER_DESC,
	KK_HID_FINGER_DESC,
	KK_HID_FINGER_DESC,
	KK_HID_FINGER_DESC,
	0x05, 0x0d,
	0x09, 0x56,        /*   Usage (Scan Time) */
	0x55, 0x0c,
	0x66, 0x01, 0x10,
	0x15, 0x00,
	0x27, 0xff, 0xff, 0x00, 0x00,
	0x75, 0x10,
	0x95, 0x01,
	0x81, 0x02,
	0x55, 0x00, 0x65, 0x00,
	0x09, 0x54,        /*   Usage (Contact Count) */
	0x15, 0x00, 0x25, 0x05, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
	0xc0               /* End Collection */
};

/* G186-D4: Birlesik USB HID Mouse Descriptor:
 * Report ID 1 = Absolute Pointer (6 B: id + buttons + X(16) + Y(16)) — dokunmatik fare kipi
 * Report ID 2 = Relative Mouse + Wheel (5 B: id + buttons + dX(8) + dY(8) + wheel(8)) — Makro dokunmatik yuzey */
static const uint8_t kk_uibc_hid_mouse_desc[] = {
	0x05, 0x01,        /* Usage Page (Generic Desktop) */
	0x09, 0x02,        /* Usage (Mouse) */
	0xa1, 0x01,        /* Collection (Application) */
	0x85, 0x01,        /*   Report ID (1) — Absolute Pointer */
	0x09, 0x01,        /*   Usage (Pointer) */
	0xa1, 0x00,        /*   Collection (Physical) */
	0x05, 0x09,        /*     Usage Page (Button) */
	0x19, 0x01,        /*     Usage Minimum (1) */
	0x29, 0x03,        /*     Usage Maximum (3) */
	0x15, 0x00,        /*     Logical Minimum (0) */
	0x25, 0x01,        /*     Logical Maximum (1) */
	0x95, 0x03,        /*     Report Count (3) */
	0x75, 0x01,        /*     Report Size (1) */
	0x81, 0x02,        /*     Input (Data,Var,Abs) */
	0x95, 0x01,        /*     Report Count (1) */
	0x75, 0x05,        /*     Report Size (5) padding */
	0x81, 0x03,        /*     Input (Const,Var,Abs) */
	0x05, 0x01,        /*     Usage Page (Generic Desktop) */
	0x09, 0x30,        /*     Usage (X) */
	0x09, 0x31,        /*     Usage (Y) */
	0x15, 0x00,        /*     Logical Minimum (0) */
	0x26, 0xff, 0x7f,  /*     Logical Maximum (32767) */
	0x75, 0x10,        /*     Report Size (16) */
	0x95, 0x02,        /*     Report Count (2) */
	0x81, 0x02,        /*     Input (Data,Var,Abs) */
	0xc0,              /*   End Collection */
	0x85, 0x02,        /*   Report ID (2) — Relative Mouse + Wheel */
	0x09, 0x01,        /*   Usage (Pointer) */
	0xa1, 0x00,        /*   Collection (Physical) */
	0x05, 0x09,        /*     Usage Page (Button) */
	0x19, 0x01,        /*     Usage Minimum (1) */
	0x29, 0x03,        /*     Usage Maximum (3) */
	0x15, 0x00,        /*     Logical Minimum (0) */
	0x25, 0x01,        /*     Logical Maximum (1) */
	0x95, 0x03,        /*     Report Count (3) */
	0x75, 0x01,        /*     Report Size (1) */
	0x81, 0x02,        /*     Input (Data,Var,Abs) */
	0x95, 0x01,        /*     Report Count (1) */
	0x75, 0x05,        /*     Report Size (5) padding */
	0x81, 0x03,        /*     Input (Const,Var,Abs) */
	0x05, 0x01,        /*     Usage Page (Generic Desktop) */
	0x09, 0x30,        /*     Usage (X) */
	0x09, 0x31,        /*     Usage (Y) */
	0x09, 0x38,        /*     Usage (Wheel) */
	0x15, 0x81,        /*     Logical Minimum (-127) */
	0x25, 0x7f,        /*     Logical Maximum (127) */
	0x75, 0x08,        /*     Report Size (8) */
	0x95, 0x03,        /*     Report Count (3) */
	0x81, 0x06,        /*     Input (Data,Var,Rel) */
	0xc0,              /*   End Collection */
	0xc0               /* End Collection */
};

/* G186-D4: Birlesik USB HID Keyboard + Consumer Control Report Descriptor:
 * Report ID 1 = Boot Keyboard (9 B: id + mod + res + 6 keycodes)
 * Report ID 2 = Consumer Control (3 B: id + 16-bit usage: Vol+/Vol-/Mute/Play/Next/Prev) */
static const uint8_t kk_uibc_hid_kbd_desc[] = {
	0x05, 0x01,        /* Usage Page (Generic Desktop) */
	0x09, 0x06,        /* Usage (Keyboard) */
	0xa1, 0x01,        /* Collection (Application) */
	0x85, 0x01,        /*   Report ID (1) */
	0x05, 0x07,        /*   Usage Page (Keyboard/Keypad) */
	0x19, 0xe0,        /*   Usage Minimum (Left Control) */
	0x29, 0xe7,        /*   Usage Maximum (Right GUI) */
	0x15, 0x00,        /*   Logical Minimum (0) */
	0x25, 0x01,        /*   Logical Maximum (1) */
	0x75, 0x01,        /*   Report Size (1) */
	0x95, 0x08,        /*   Report Count (8) */
	0x81, 0x02,        /*   Input (Data,Var,Abs) — Modifier byte */
	0x95, 0x01,        /*   Report Count (1) */
	0x75, 0x08,        /*   Report Size (8) */
	0x81, 0x03,        /*   Input (Const) — Reserved byte */
	0x95, 0x06,        /*   Report Count (6) */
	0x75, 0x08,        /*   Report Size (8) */
	0x15, 0x00,        /*   Logical Minimum (0) */
	0x25, 0x65,        /*   Logical Maximum (101) */
	0x05, 0x07,        /*   Usage Page (Keyboard/Keypad) */
	0x19, 0x00,        /*   Usage Minimum (0) */
	0x29, 0x65,        /*   Usage Maximum (101) */
	0x81, 0x00,        /*   Input (Data,Array) — 6 keycodes */
	0xc0,              /* End Collection */
	0x05, 0x0c,        /* Usage Page (Consumer) */
	0x09, 0x01,        /* Usage (Consumer Control) */
	0xa1, 0x01,        /* Collection (Application) */
	0x85, 0x02,        /*   Report ID (2) */
	0x19, 0x00,        /*   Usage Minimum (0) */
	0x2a, 0x3c, 0x02,  /*   Usage Maximum (0x023C) */
	0x15, 0x00,        /*   Logical Minimum (0) */
	0x26, 0x3c, 0x02,  /*   Logical Maximum (0x023C) */
	0x95, 0x01,        /*   Report Count (1) */
	0x75, 0x10,        /*   Report Size (16) */
	0x81, 0x00,        /*   Input (Data,Array) */
	0xc0               /* End Collection */
};

/* WFD v1.1 Bolum 4.11.3 HIDC UIBC ikili paketi (4B UIBC + 5B HIDC baslik + payload) */
static inline size_t kk_uibc_hidc_sar(uint8_t *out, size_t max_out, uint8_t hid_tip,
				      uint8_t usage, const uint8_t *veri, size_t vlen)
{
	size_t total = 4u + 5u + vlen;

	if (!out || !veri || total > max_out)
		return 0;
	out[0] = 0x00u;
	out[1] = KK_UIBC_CAT_HIDC;
	out[2] = (uint8_t)((total >> 8) & 0xffu);
	out[3] = (uint8_t)(total & 0xffu);
	out[4] = KK_UIBC_HIDC_PATH_USB;
	out[5] = hid_tip;
	out[6] = usage;
	out[7] = (uint8_t)((vlen >> 8) & 0xffu);
	out[8] = (uint8_t)(vlen & 0xffu);
	memcpy(out + 9u, veri, vlen);
	return total;
}

typedef int (*kk_uibc_tx_cb)(const uint8_t *pkt, size_t len, void *ctx);

static inline uint16_t kk_uibc_scan_time_al(struct kk_uibc_durum *u)
{
	struct timespec ts;
	uint64_t now_us;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	now_us = (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)(ts.tv_nsec / 1000l);
	if (u->t0_us == 0)
		u->t0_us = now_us;
	uint16_t st = (uint16_t)(((now_us - u->t0_us) / 100ull) & 0xffffu);
	if (st == u->scan_time)
		st = (uint16_t)(u->scan_time + 1u);
	u->scan_time = st;
	return st;
}

static inline int kk_uibc_hidc_desc_gonder(struct kk_uibc_durum *u, kk_uibc_tx_cb cb, void *ctx)
{
	uint8_t dpkt[640];
	uint8_t hid_tip;
	const uint8_t *desc;
	size_t desc_len, dlen;
	int ret = 0;

	if (!u || !cb || !u->hidc)
		return 0;
	if (!u->hidc_desc_gitti) {
		if (u->hidc_fare) {
			hid_tip = KK_UIBC_HIDC_TIP_MOUSE;
			desc = kk_uibc_hid_mouse_desc;
			desc_len = sizeof(kk_uibc_hid_mouse_desc);
		} else if (u->multitouch) {
			hid_tip = KK_UIBC_HIDC_TIP_MT;
			desc = kk_uibc_hid_mt_desc;
			desc_len = sizeof(kk_uibc_hid_mt_desc);
		} else {
			hid_tip = KK_UIBC_HIDC_TIP_ST;
			desc = kk_uibc_hid_st_desc;
			desc_len = sizeof(kk_uibc_hid_st_desc);
		}
		dlen = kk_uibc_hidc_sar(dpkt, sizeof(dpkt), hid_tip, KK_UIBC_HIDC_USG_DESC, desc, desc_len);
		if (dlen > 0 && cb(dpkt, dlen, ctx) == 0) {
			u->hidc_desc_gitti = 1;
			if (u->hidc_fare) u->hidc_mouse_desc_gitti = 1;
			ret = 1;
		} else {
			return -1;
		}
	}
	if (u->hidc_kbd && !u->hidc_kbd_desc_gitti) {
		dlen = kk_uibc_hidc_sar(dpkt, sizeof(dpkt), KK_UIBC_HIDC_TIP_KBD, KK_UIBC_HIDC_USG_DESC,
					kk_uibc_hid_kbd_desc, sizeof(kk_uibc_hid_kbd_desc));
		if (dlen > 0 && cb(dpkt, dlen, ctx) == 0)
			u->hidc_kbd_desc_gitti = 1;
	}
	if (u->hidc_mouse_var && !u->hidc_mouse_desc_gitti) {
		dlen = kk_uibc_hidc_sar(dpkt, sizeof(dpkt), KK_UIBC_HIDC_TIP_MOUSE, KK_UIBC_HIDC_USG_DESC,
					kk_uibc_hid_mouse_desc, sizeof(kk_uibc_hid_mouse_desc));
		if (dlen > 0 && cb(dpkt, dlen, ctx) == 0)
			u->hidc_mouse_desc_gitti = 1;
	}
	return ret;
}

/* G159-D + G186-D4: Klavye kisayolu gonder (HIDC Keyboard Report ID 1 veya WFD GENERIC). */
static inline int kk_uibc_klavye_tus(struct kk_uibc_durum *u, uint8_t mod, uint8_t hid_key,
				     uint16_t gen_k1, uint16_t gen_k2,
				     kk_uibc_tx_cb cb, void *ctx)
{
	if (!u || !cb || !u->etkin || u->tcp_fd < 0 || u->baglaniyor)
		return -1;
	if (u->hidc) {
		uint8_t rpt[9], pkt[32];
		size_t plen;
		if (!u->hidc_kbd_desc_gitti) {
			uint8_t dpkt[160];
			size_t dl = kk_uibc_hidc_sar(dpkt, sizeof(dpkt), KK_UIBC_HIDC_TIP_KBD,
						     KK_UIBC_HIDC_USG_DESC, kk_uibc_hid_kbd_desc,
						     sizeof(kk_uibc_hid_kbd_desc));
			if (dl > 0 && cb(dpkt, dl, ctx) == 0)
				u->hidc_kbd_desc_gitti = 1;
		}
		memset(rpt, 0, sizeof(rpt));
		rpt[0] = 0x01u; /* Report ID 1: Keyboard */
		rpt[1] = mod;
		rpt[3] = hid_key;
		plen = kk_uibc_hidc_sar(pkt, sizeof(pkt), KK_UIBC_HIDC_TIP_KBD,
					KK_UIBC_HIDC_USG_RPT, rpt, sizeof(rpt));
		if (!plen || cb(pkt, plen, ctx) != 0) {
			u->tx_hata++;
			return -1;
		}
		memset(rpt, 0, sizeof(rpt));
		rpt[0] = 0x01u;
		plen = kk_uibc_hidc_sar(pkt, sizeof(pkt), KK_UIBC_HIDC_TIP_KBD,
					KK_UIBC_HIDC_USG_RPT, rpt, sizeof(rpt));
		if (!plen || cb(pkt, plen, ctx) != 0) {
			u->tx_hata++;
			return -1;
		}
		u->tx_key++;
		return 0;
	}
	/* WFD GENERIC KeyDown + KeyUp */
	uint8_t pkt[32];
	size_t plen = kk_uibc_genel_tus_paket(pkt, sizeof(pkt), KK_UIBC_TIP_KEY_DOWN, gen_k1, gen_k2);
	if (!plen || cb(pkt, plen, ctx) != 0) {
		u->tx_hata++;
		return -1;
	}
	plen = kk_uibc_genel_tus_paket(pkt, sizeof(pkt), KK_UIBC_TIP_KEY_UP, gen_k1, gen_k2);
	if (!plen || cb(pkt, plen, ctx) != 0) {
		u->tx_hata++;
		return -1;
	}
	u->tx_key++;
	return 0;
}

/* G186-D4: Medya tusu (HIDC Consumer Control Report ID 2: Vol+/Vol-/Mute/Play/Next/Prev) */
static inline int kk_uibc_medya_tus(struct kk_uibc_durum *u, uint16_t usage,
				    kk_uibc_tx_cb cb, void *ctx)
{
	uint8_t rpt[3], pkt[32];
	size_t plen;

	if (!u || !cb || !u->etkin || u->tcp_fd < 0 || u->baglaniyor || !u->hidc || !u->hidc_kbd)
		return -1;
	if (!u->hidc_kbd_desc_gitti) {
		uint8_t dpkt[160];
		size_t dl = kk_uibc_hidc_sar(dpkt, sizeof(dpkt), KK_UIBC_HIDC_TIP_KBD,
					     KK_UIBC_HIDC_USG_DESC, kk_uibc_hid_kbd_desc,
					     sizeof(kk_uibc_hid_kbd_desc));
		if (dl > 0 && cb(dpkt, dl, ctx) == 0)
			u->hidc_kbd_desc_gitti = 1;
	}
	rpt[0] = 0x02u; /* Report ID 2: Consumer Control */
	rpt[1] = (uint8_t)(usage & 0xffu);
	rpt[2] = (uint8_t)((usage >> 8) & 0xffu);
	plen = kk_uibc_hidc_sar(pkt, sizeof(pkt), KK_UIBC_HIDC_TIP_KBD,
				KK_UIBC_HIDC_USG_RPT, rpt, sizeof(rpt));
	if (!plen || cb(pkt, plen, ctx) != 0) { u->tx_hata++; return -1; }
	rpt[1] = 0u;
	rpt[2] = 0u;
	plen = kk_uibc_hidc_sar(pkt, sizeof(pkt), KK_UIBC_HIDC_TIP_KBD,
				KK_UIBC_HIDC_USG_RPT, rpt, sizeof(rpt));
	if (!plen || cb(pkt, plen, ctx) != 0) { u->tx_hata++; return -1; }
	u->tx_media++;
	return 0;
}

/* G186-D4: Goreli fare + tekerlek (HIDC Mouse Report ID 2; tiklama ise bas+birak) */
static inline int kk_uibc_fare_goreli(struct kk_uibc_durum *u, int dx, int dy,
				      uint8_t btn, int wheel,
				      kk_uibc_tx_cb cb, void *ctx)
{
	uint8_t rpt[5], pkt[32];
	size_t plen;

	if (!u || !cb || !u->etkin || u->tcp_fd < 0 || u->baglaniyor || !u->hidc || !u->hidc_mouse_var)
		return -1;
	if (!u->hidc_mouse_desc_gitti) {
		uint8_t dpkt[160];
		size_t dl = kk_uibc_hidc_sar(dpkt, sizeof(dpkt), KK_UIBC_HIDC_TIP_MOUSE,
					     KK_UIBC_HIDC_USG_DESC, kk_uibc_hid_mouse_desc,
					     sizeof(kk_uibc_hid_mouse_desc));
		if (dl > 0 && cb(dpkt, dl, ctx) == 0)
			u->hidc_mouse_desc_gitti = 1;
	}
	if (dx < -127) dx = -127; else if (dx > 127) dx = 127;
	if (dy < -127) dy = -127; else if (dy > 127) dy = 127;
	if (wheel < -127) wheel = -127; else if (wheel > 127) wheel = 127;
	rpt[0] = 0x02u; /* Report ID 2: Relative Mouse + Wheel */
	rpt[1] = (uint8_t)(btn & 0x07u);
	rpt[2] = (uint8_t)(int8_t)dx;
	rpt[3] = (uint8_t)(int8_t)dy;
	rpt[4] = (uint8_t)(int8_t)wheel;
	plen = kk_uibc_hidc_sar(pkt, sizeof(pkt), KK_UIBC_HIDC_TIP_MOUSE,
				KK_UIBC_HIDC_USG_RPT, rpt, sizeof(rpt));
	if (!plen || cb(pkt, plen, ctx) != 0) { u->tx_hata++; return -1; }
	if (btn != 0 && dx == 0 && dy == 0 && wheel == 0) {
		rpt[1] = 0u;
		plen = kk_uibc_hidc_sar(pkt, sizeof(pkt), KK_UIBC_HIDC_TIP_MOUSE,
					KK_UIBC_HIDC_USG_RPT, rpt, sizeof(rpt));
		if (!plen || cb(pkt, plen, ctx) != 0) { u->tx_hata++; return -1; }
	}
	u->tx_mouse++;
	return 0;
}

/* Linux input_event (EV_ABS / EV_SYN) besle; kirpma dikdortgeni ile UIBC paketi uret */
static inline void kk_uibc_ev_besle_bolge(struct kk_uibc_durum *u, const struct input_event *ev,
					  int yatay, uint32_t ox, uint32_t oy, uint32_t out_w, uint32_t out_h,
					  uint32_t src_x0, uint32_t src_y0, uint32_t src_cw, uint32_t src_ch,
					  int vid_w, int vid_h, kk_uibc_tx_cb cb, void *ctx)
{
	if (!u || !ev)
		return;
	if (ev->type == EV_ABS) {
		if (ev->code == ABS_MT_SLOT) {
			if (ev->value >= 0 && ev->value < KK_UIBC_MAX_SLOT)
				u->aktif_slot = ev->value;
		} else if (ev->code == ABS_MT_TRACKING_ID) {
			struct kk_uibc_slot *s = &u->sl[u->aktif_slot];
			s->aktif = (ev->value >= 0) ? 1 : 0;
			s->degisti = 1;
		} else if (ev->code == ABS_MT_POSITION_X) {
			struct kk_uibc_slot *s = &u->sl[u->aktif_slot];
			s->raw_x = ev->value;
			s->degisti = 1;
		} else if (ev->code == ABS_MT_POSITION_Y) {
			struct kk_uibc_slot *s = &u->sl[u->aktif_slot];
			s->raw_y = ev->value;
			s->degisti = 1;
		}
		return;
	}
	if (ev->type != EV_SYN || ev->code != SYN_REPORT)
		return;

	int maks_s = (u->multitouch && !u->hidc_fare) ? KK_UIBC_MAX_SLOT : 1;
	int yeni_in = 0, yeni_kalk = 0, hareket = 0;
	struct kk_uibc_nokta pts[KK_UIBC_MAX_SLOT];
	uint8_t pt_aktif[KK_UIBC_MAX_SLOT];
	unsigned n_ptr = 0;

	for (int i = 0; i < maks_s; i++) {
		struct kk_uibc_slot *s = &u->sl[i];
		if (s->aktif && !s->onceki_aktif) yeni_in = 1;
		else if (!s->aktif && s->onceki_aktif) yeni_kalk = 1;
		else if (s->aktif && s->degisti) hareket = 1;
	}

	if (!yeni_in && !yeni_kalk && !hareket)
		return;

	uint8_t tip = yeni_in ? KK_UIBC_TIP_DOWN : (yeni_kalk ? KK_UIBC_TIP_UP : KK_UIBC_TIP_MOVE);
	for (int i = 0; i < maks_s; i++) {
		struct kk_uibc_slot *s = &u->sl[i];
		int dahil = (tip == KK_UIBC_TIP_UP) ? (s->onceki_aktif || s->aktif) : s->aktif;
		if (!dahil)
			continue;
		uint16_t vx = 0, vy = 0;
		if (!kk_uibc_esle_bolge(s->raw_x, s->raw_y, yatay, ox, oy, out_w, out_h,
					src_x0, src_y0, src_cw, src_ch, vid_w, vid_h, &vx, &vy)) {
			u->kenar_red++;
			continue;
		}
		pts[n_ptr].id = (uint8_t)i;
		pts[n_ptr].x = vx;
		pts[n_ptr].y = vy;
		pt_aktif[n_ptr] = s->aktif ? 1u : 0u;
		n_ptr++;
	}

	for (int i = 0; i < maks_s; i++) {
		u->sl[i].onceki_aktif = u->sl[i].aktif;
		u->sl[i].degisti = 0;
	}

	if (n_ptr == 0 || !cb)
		return;

	if (u->hidc) {
		if (!u->hidc_desc_gitti)
			kk_uibc_hidc_desc_gonder(u, cb, ctx);

		if (u->hidc_fare) {
			uint16_t hx = (uint16_t)(((uint32_t)pts[0].x * 32767u) / (uint32_t)(vid_w > 1 ? vid_w - 1 : 1));
			uint16_t hy = (uint16_t)(((uint32_t)pts[0].y * 32767u) / (uint32_t)(vid_h > 1 ? vid_h - 1 : 1));
			uint8_t rpt[6];
			rpt[0] = 0x01u; /* Report ID 1: Absolute Pointer */
			rpt[1] = pt_aktif[0] ? 0x01u : 0x00u;
			rpt[2] = (uint8_t)(hx & 0xffu);
			rpt[3] = (uint8_t)((hx >> 8) & 0xffu);
			rpt[4] = (uint8_t)(hy & 0xffu);
			rpt[5] = (uint8_t)((hy >> 8) & 0xffu);
			uint8_t pkt[32];
			size_t plen = kk_uibc_hidc_sar(pkt, sizeof(pkt), KK_UIBC_HIDC_TIP_MOUSE,
						       KK_UIBC_HIDC_USG_RPT, rpt, sizeof(rpt));
			if (plen > 0) {
				if (cb(pkt, plen, ctx) == 0) {
					if (tip == KK_UIBC_TIP_DOWN) u->tx_down++;
					else if (tip == KK_UIBC_TIP_UP) u->tx_up++;
					else u->tx_move++;
				} else {
					u->tx_hata++;
				}
			}
			return;
		}

		if (!u->multitouch) {
			/* SingleTouch/USB (5 B, Feature'suz) */
			uint16_t hx = (uint16_t)(((uint32_t)pts[0].x * 32767u) / (uint32_t)(vid_w > 1 ? vid_w - 1 : 1));
			uint16_t hy = (uint16_t)(((uint32_t)pts[0].y * 32767u) / (uint32_t)(vid_h > 1 ? vid_h - 1 : 1));
			uint8_t rpt[5];
			rpt[0] = pt_aktif[0] ? 0x03u : 0x00u; /* TipSwitch(b0)+InRange(b1) */
			rpt[1] = (uint8_t)(hx & 0xffu);
			rpt[2] = (uint8_t)((hx >> 8) & 0xffu);
			rpt[3] = (uint8_t)(hy & 0xffu);
			rpt[4] = (uint8_t)((hy >> 8) & 0xffu);
			uint8_t pkt[32];
			size_t plen = kk_uibc_hidc_sar(pkt, sizeof(pkt), KK_UIBC_HIDC_TIP_ST,
						       KK_UIBC_HIDC_USG_RPT, rpt, sizeof(rpt));
			if (plen > 0) {
				if (cb(pkt, plen, ctx) == 0) {
					if (tip == KK_UIBC_TIP_DOWN) u->tx_down++;
					else if (tip == KK_UIBC_TIP_UP) u->tx_up++;
					else u->tx_move++;
				} else {
					u->tx_hata++;
				}
			}
			return;
		}

		uint8_t rpt[34];
		memset(rpt, 0, sizeof(rpt));
		rpt[0] = 0x01u; /* Report ID 1 */
		for (unsigned i = 0; i < n_ptr && i < KK_UIBC_MAX_SLOT; i++) {
			uint16_t hx = (uint16_t)(((uint32_t)pts[i].x * 32767u) / (uint32_t)(vid_w > 1 ? vid_w - 1 : 1));
			uint16_t hy = (uint16_t)(((uint32_t)pts[i].y * 32767u) / (uint32_t)(vid_h > 1 ? vid_h - 1 : 1));
			size_t o = 1u + i * 6u;
			rpt[o + 0] = pt_aktif[i] ? 0x07u : 0x01u;
			rpt[o + 1] = pts[i].id;
			rpt[o + 2] = (uint8_t)(hx & 0xffu);
			rpt[o + 3] = (uint8_t)((hx >> 8) & 0xffu);
			rpt[o + 4] = (uint8_t)(hy & 0xffu);
			rpt[o + 5] = (uint8_t)((hy >> 8) & 0xffu);
		}
		uint16_t stime = kk_uibc_scan_time_al(u);
		rpt[31] = (uint8_t)(stime & 0xffu);
		rpt[32] = (uint8_t)((stime >> 8) & 0xffu);
		rpt[33] = (uint8_t)n_ptr;
		uint8_t pkt[64];
		size_t plen = kk_uibc_hidc_sar(pkt, sizeof(pkt), KK_UIBC_HIDC_TIP_MT,
					       KK_UIBC_HIDC_USG_RPT, rpt, sizeof(rpt));
		if (plen > 0) {
			if (cb(pkt, plen, ctx) == 0) {
				if (tip == KK_UIBC_TIP_DOWN) u->tx_down++;
				else if (tip == KK_UIBC_TIP_UP) u->tx_up++;
				else u->tx_move++;
			} else {
				u->tx_hata++;
			}
		}
		return;
	}

	uint8_t pkt[64];
	size_t plen = kk_uibc_paket_uret(pkt, sizeof(pkt), tip, pts, n_ptr);
	if (plen > 0) {
		if (cb(pkt, plen, ctx) == 0) {
			if (tip == KK_UIBC_TIP_DOWN) u->tx_down++;
			else if (tip == KK_UIBC_TIP_UP) u->tx_up++;
			else u->tx_move++;
		} else {
			u->tx_hata++;
		}
	}
}

static inline void kk_uibc_ev_besle(struct kk_uibc_durum *u, const struct input_event *ev,
				    int yatay, uint32_t ox, uint32_t oy, uint32_t out_w, uint32_t out_h,
				    int vid_w, int vid_h, kk_uibc_tx_cb cb, void *ctx)
{
	kk_uibc_ev_besle_bolge(u, ev, yatay, ox, oy, out_w, out_h,
			       0u, 0u, (uint32_t)vid_w, (uint32_t)vid_h,
			       vid_w, vid_h, cb, ctx);
}

#endif /* KK_UIBC_H */
