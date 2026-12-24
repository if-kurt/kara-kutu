/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G154 (G146 + HIDC): Wi-Fi Display v1.1 UIBC (User Input Back Channel).
 * - Protokol: WFD v1.1 Bolum 4.11 — hem GENERIC (SingleTouch / MultiTouch) hem
 *   HIDC (USB HID Digitizer MultiTouch/SingleTouch Report Descriptor + Input Report).
 * - Cihaz dokunmatik evdev (ABS_MT_SLOT / TRACKING_ID / POSITION_X / POSITION_Y) okur;
 *   EVIOCGRAB kullanmaz (kk-dokun cift-izle ile cakismaz).
 * - 90° yatay (yatay=1) ve dikey (yatay=0) ters koordinat eslemesi; siyah kenar dokunuslari reddedilir.
 * - Kural 22: koordinat, IP veya kimlik gunluge basilmaz; yalniz olay sayaclari tutulur.
 */
#ifndef KK_UIBC_H
#define KK_UIBC_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <linux/input.h>

#define KK_UIBC_MAX_SLOT	5
#define KK_UIBC_TIP_DOWN	0x00u
#define KK_UIBC_TIP_UP		0x01u
#define KK_UIBC_TIP_MOVE	0x02u

#define KK_UIBC_CAT_GENERIC	0u
#define KK_UIBC_CAT_HIDC	1u
#define KK_UIBC_HIDC_PATH_USB	1u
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
	int istendi;		/* --uibc CLI bayragi */
	int etkin;		/* RTSP wfd_uibc_setting: enable */
	int multitouch;		/* M4'te MultiTouch onaylandi */
	int hidc;		/* M4'te HIDC secildi (Windows Miracast) */
	int hidc_desc_gitti;	/* HIDC Report Descriptor baglanti basinda gonderildi */
	unsigned port;		/* Windows TCP UIBC portu */

	int tcp_fd;
	int baglaniyor;
	int ev_fd;

	int aktif_slot;
	struct kk_uibc_slot sl[KK_UIBC_MAX_SLOT];

	unsigned long tx_down;
	unsigned long tx_move;
	unsigned long tx_up;
	unsigned long kenar_red;
	unsigned long tx_hata;
};

static inline void kk_uibc_sifirla(struct kk_uibc_durum *u)
{
	u->etkin = 0;
	u->multitouch = 0;
	u->hidc = 0;
	u->hidc_desc_gitti = 0;
	u->port = 0;
	u->baglaniyor = 0;
	u->aktif_slot = 0;
	memset(u->sl, 0, sizeof(u->sl));
}

/* M3 yaniti: uibc_acik=1 -> Touch (GENERIC+HIDC); uibc_acik=2 (--uibc-tam) -> Keyboard+Mouse+Touch */
static inline const char *kk_uibc_m3_satir(int uibc_acik)
{
	if (!uibc_acik)
		return "wfd_uibc_capability: none\r\n";
	if (uibc_acik >= 2)
		return "wfd_uibc_capability: input_category_list=GENERIC, HIDC; generic_cap_list=Keyboard, Mouse, SingleTouch, MultiTouch; hidc_cap_list=Keyboard/USB, Mouse/USB, SingleTouch/USB, MultiTouch/USB; port=none\r\n";
	return "wfd_uibc_capability: input_category_list=GENERIC, HIDC; generic_cap_list=SingleTouch, MultiTouch; hidc_cap_list=SingleTouch/USB, MultiTouch/USB; port=none\r\n";
}

/* M4/M14 SET_PARAMETER satirindan port, HIDC ve MultiTouch secimini ayristir */
static inline void kk_uibc_cap_coz(struct kk_uibc_durum *u, const char *val)
{
	const char *p;

	if (!u || !val)
		return;
	if (strstr(val, "MultiTouch"))
		u->multitouch = 1;
	/* M4'te input_category_list=HIDC veya hidc_cap_list!=none gelirse HIDC kullan */
	if (strstr(val, "HIDC") && !strstr(val, "hidc_cap_list=none"))
		u->hidc = 1;
	else if (strstr(val, "input_category_list=HIDC"))
		u->hidc = 1;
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

/* Ekran dokunus koordinatini (tx, ty) video koordinatina (vx, vy) esle.
 * Siyah kenar bolgesiyse 0 doner; video icindeyse 1 doner.
 */
static inline int kk_uibc_esle(int tx, int ty, int yatay,
			       uint32_t ox, uint32_t oy, uint32_t out_w, uint32_t out_h,
			       int vid_w, int vid_h, uint16_t *vx, uint16_t *vy)
{
	uint32_t rx, ry;
	uint32_t x, y;

	if (!out_w || !out_h || vid_w <= 0 || vid_h <= 0)
		return 0;
	if (tx < (int)ox || tx >= (int)(ox + out_w) || ty < (int)oy || ty >= (int)(oy + out_h))
		return 0;
	rx = (uint32_t)(tx - (int)ox);
	ry = (uint32_t)(ty - (int)oy);
	if (yatay) {
		/* 90° CW tersi: ry -> vx (0..vid_w-1), rx -> vy (vid_h-1..0) */
		x = (uint32_t)(((uint64_t)ry * (uint32_t)vid_w) / out_h);
		y = (uint32_t)(vid_h - 1) - (uint32_t)(((uint64_t)rx * (uint32_t)vid_h) / out_w);
	} else {
		x = (uint32_t)(((uint64_t)rx * (uint32_t)vid_w) / out_w);
		y = (uint32_t)(((uint64_t)ry * (uint32_t)vid_h) / out_h);
	}
	if (x >= (uint32_t)vid_w) x = (uint32_t)(vid_w - 1);
	if (y >= (uint32_t)vid_h) y = (uint32_t)(vid_h - 1);
	*vx = (uint16_t)x;
	*vy = (uint16_t)y;
	return 1;
}

/* WFD v1.1 Bolum 4.11.2 GENERIC UIBC ikili paketi uret (Big-Endian). */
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

	/* UIBC baslik: Ver=0 (3b), T=0 (1b), Res=0 (8b), InputCat=0 GENERIC (4b), Length (16b) */
	out[0] = 0x00u;
	out[1] = 0x00u;
	out[2] = (uint8_t)((total_len >> 8) & 0xffu);
	out[3] = (uint8_t)(total_len & 0xffu);

	/* Generic Input Body: TypeID (1B) + Length (2B) + NumPointers (1B) + [ID(1B) X(2B) Y(2B)]*N */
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

/* Windows uyumlu USB HID Digitizer MultiTouch (5 parmak, 0..32767) Report Descriptor.
 * Rapor ID 1: 5 x [TipSwitch(1b)+InRange(1b)+Pad(6b), ContactID(1B), X(2B LE), Y(2B LE)] + ContactCount(1B) = 32 B.
 */
static const uint8_t kk_uibc_hid_mt_desc[] = {
	0x05, 0x0d,        /* Usage Page (Digitizers) */
	0x09, 0x04,        /* Usage (Touch Screen) */
	0xa1, 0x01,        /* Collection (Application) */
	0x85, 0x01,        /*   Report ID (1) */
	/* 5 parmak (her biri 6 B: flags, id, x_lo, x_hi, y_lo, y_hi) */
	0x09, 0x22, 0xa1, 0x02, 0x09, 0x42, 0x09, 0x32, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
	0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xff, 0x7f, 0x75, 0x10,
	0x09, 0x30, 0x09, 0x31, 0x95, 0x02, 0x81, 0x02, 0xc0,
	0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02, 0x09, 0x42, 0x09, 0x32, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
	0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xff, 0x7f, 0x75, 0x10,
	0x09, 0x30, 0x09, 0x31, 0x95, 0x02, 0x81, 0x02, 0xc0,
	0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02, 0x09, 0x42, 0x09, 0x32, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
	0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xff, 0x7f, 0x75, 0x10,
	0x09, 0x30, 0x09, 0x31, 0x95, 0x02, 0x81, 0x02, 0xc0,
	0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02, 0x09, 0x42, 0x09, 0x32, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
	0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xff, 0x7f, 0x75, 0x10,
	0x09, 0x30, 0x09, 0x31, 0x95, 0x02, 0x81, 0x02, 0xc0,
	0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02, 0x09, 0x42, 0x09, 0x32, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
	0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xff, 0x7f, 0x75, 0x10,
	0x09, 0x30, 0x09, 0x31, 0x95, 0x02, 0x81, 0x02, 0xc0,
	/* Contact Count */
	0x05, 0x0d, 0x09, 0x54, 0x15, 0x00, 0x25, 0x05, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
	/* Contact Count Maximum (Feature Report ID 2, Windows HID Digitizer uyumu) */
	0x85, 0x02, 0x09, 0x55, 0x15, 0x00, 0x25, 0x05, 0x75, 0x08, 0x95, 0x01, 0xb1, 0x02,
	0xc0               /* End Collection */
};

/* WFD v1.1 Bolum 4.11.3 HIDC UIBC ikili paketi (4B UIBC + 5B HIDC baslik + payload) */
static inline size_t kk_uibc_hidc_sar(uint8_t *out, size_t max_out, uint8_t hid_tip,
				      uint8_t usage, const uint8_t *veri, size_t vlen)
{
	size_t total = 4u + 5u + vlen;

	if (!out || !veri || total > max_out)
		return 0;
	/* UIBC hdr: InputCat=1 (HIDC) */
	out[0] = 0x00u;
	out[1] = KK_UIBC_CAT_HIDC;
	out[2] = (uint8_t)((total >> 8) & 0xffu);
	out[3] = (uint8_t)(total & 0xffu);
	/* HIDC body hdr: InputPath(1B), HIDType(1B), Usage(1B), Length(2B BE) */
	out[4] = KK_UIBC_HIDC_PATH_USB;
	out[5] = hid_tip;
	out[6] = usage;
	out[7] = (uint8_t)((vlen >> 8) & 0xffu);
	out[8] = (uint8_t)(vlen & 0xffu);
	memcpy(out + 9u, veri, vlen);
	return total;
}

typedef int (*kk_uibc_tx_cb)(const uint8_t *pkt, size_t len, void *ctx);

static inline int kk_uibc_hidc_desc_gonder(struct kk_uibc_durum *u, kk_uibc_tx_cb cb, void *ctx)
{
	uint8_t dpkt[352];
	uint8_t hid_tip;
	size_t dlen;

	if (!u || !cb || !u->hidc || u->hidc_desc_gitti)
		return 0;
	hid_tip = u->multitouch ? KK_UIBC_HIDC_TIP_MT : KK_UIBC_HIDC_TIP_ST;
	dlen = kk_uibc_hidc_sar(dpkt, sizeof(dpkt), hid_tip, KK_UIBC_HIDC_USG_DESC,
				kk_uibc_hid_mt_desc, sizeof(kk_uibc_hid_mt_desc));
	if (dlen > 0 && cb(dpkt, dlen, ctx) == 0) {
		u->hidc_desc_gitti = 1;
		return 1;
	}
	return -1;
}

/* Linux input_event (EV_ABS / EV_SYN) besle; SYN_REPORT gelince UIBC paketi uretip cb'ye verir */
static inline void kk_uibc_ev_besle(struct kk_uibc_durum *u, const struct input_event *ev,
				    int yatay, uint32_t ox, uint32_t oy, uint32_t out_w, uint32_t out_h,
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

	int maks_s = u->multitouch ? KK_UIBC_MAX_SLOT : 1;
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
		if (!kk_uibc_esle(s->raw_x, s->raw_y, yatay, ox, oy, out_w, out_h, vid_w, vid_h, &vx, &vy)) {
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
		uint8_t hid_tip = u->multitouch ? KK_UIBC_HIDC_TIP_MT : KK_UIBC_HIDC_TIP_ST;
		if (!u->hidc_desc_gitti) {
			uint8_t dpkt[320];
			size_t dlen = kk_uibc_hidc_sar(dpkt, sizeof(dpkt), hid_tip,
						       KK_UIBC_HIDC_USG_DESC,
						       kk_uibc_hid_mt_desc, sizeof(kk_uibc_hid_mt_desc));
			if (dlen > 0 && cb(dpkt, dlen, ctx) == 0)
				u->hidc_desc_gitti = 1;
		}
		uint8_t rpt[32];
		memset(rpt, 0, sizeof(rpt));
		rpt[0] = 0x01u; /* Report ID 1 */
		for (unsigned i = 0; i < n_ptr && i < KK_UIBC_MAX_SLOT; i++) {
			uint16_t hx = (uint16_t)(((uint32_t)pts[i].x * 32767u) / (uint32_t)(vid_w > 1 ? vid_w - 1 : 1));
			uint16_t hy = (uint16_t)(((uint32_t)pts[i].y * 32767u) / (uint32_t)(vid_h > 1 ? vid_h - 1 : 1));
			size_t o = 1u + i * 6u;
			rpt[o + 0] = pt_aktif[i] ? 0x03u : 0x00u; /* TipSwitch | InRange */
			rpt[o + 1] = pts[i].id;
			rpt[o + 2] = (uint8_t)(hx & 0xffu);
			rpt[o + 3] = (uint8_t)((hx >> 8) & 0xffu);
			rpt[o + 4] = (uint8_t)(hy & 0xffu);
			rpt[o + 5] = (uint8_t)((hy >> 8) & 0xffu);
		}
		rpt[31] = (uint8_t)n_ptr;
		uint8_t pkt[64];
		size_t plen = kk_uibc_hidc_sar(pkt, sizeof(pkt), hid_tip, KK_UIBC_HIDC_USG_RPT, rpt, sizeof(rpt));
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

#endif /* KK_UIBC_H */
