/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G135 (MS-MICE E1b): ortak P2P + WSC(MS-MICE) + WFD IE uretici ve dogrulayici.
 * Saf C (cekirdek basligi gerektirmez): hem HCC beyaz listesi (kk_m3b_tx_liste.h) hem WAL kapisi
 * hem de konak birim testi ayni kurallari birebir uygular. MAC/kimlik gunluge basilmaz.
 */
#ifndef KK_P2P_E1B_H
#define KK_P2P_E1B_H

#define KK_P2P_E1B_AD		"Kara Kutu"
#define KK_P2P_E1B_AD_LEN	9u
#define KK_P2P_E1B_HOST		"kara-kutu"
#define KK_P2P_E1B_HOST_LEN	9u
#define KK_P2P_E1B_APP_IE_MAX	496u	/* WLAN_WPS_IE_MAX_SIZE (528 - 32) */
#define KK_P2P_E1B_PRBRSP_MAX	512u
#define KK_P2P_E1B_MAX_SN	10u	/* saniyede en cok 10 Probe Response yaniti */
/* [MS-MICE] 2.2.8.1 CapabilityInfo: X(0..1)=00 D(2)=0 C(3..5)=001(v1) B(6)=0 A(7)=1 -> 0x05 */
#define KK_P2P_E1B_MICE_CAP	0x05u

static inline unsigned int kk_p2p_be16(const unsigned char *p) { return ((unsigned int)p[0] << 8) | p[1]; }
static inline unsigned int kk_p2p_le16(const unsigned char *p) { return p[0] | ((unsigned int)p[1] << 8); }
static inline int kk_p2p_e1b_kanal_ok(unsigned int ch) { return ch == 1 || ch == 6 || ch == 11; }

/* Gelen 802.11 Probe Request cercevesinde WFA P2P IE (0xDD, 50:6F:9A:09) var mi? */
static inline int kk_p2p_e1b_prbreq_p2p_var(const unsigned char *f, unsigned int len)
{
	unsigned int i = 24;

	if (!f || len < 24 || (f[0] & 0xfc) != 0x40)
		return 0;
	while (i + 2 <= len) {
		unsigned int id = f[i], l = f[i + 1];

		if (i + 2 + l > len)
			break;
		if (id == 0xdd && l >= 4 && f[i + 2] == 0x50 && f[i + 3] == 0x6f && f[i + 4] == 0x9a && f[i + 5] == 0x09)
			return 1;
		i += 2 + l;
	}
	return 0;
}

static inline const char *kk_p2p_e1b_wsc_dogrula(const unsigned char *p, unsigned int n, int *ad_ok)
{
	unsigned int i = 0;

	while (i < n) {
		unsigned int t, l;

		if (i + 4 > n)
			return "WSC TLV kesik";
		t = kk_p2p_be16(p + i);
		l = kk_p2p_be16(p + i + 2);
		i += 4;
		if (i + l > n)
			return "WSC TLV boy asimi";
		switch (t) {
		case 0x1011:	/* Device Name */
			if (l != KK_P2P_E1B_AD_LEN || memcmp(p + i, KK_P2P_E1B_AD, KK_P2P_E1B_AD_LEN))
				return "WSC Device Name 'Kara Kutu' degil";
			*ad_ok |= 1;
			break;
		case 0x1049: {	/* Vendor Extension */
			if (l < 3)
				return "WSC Vendor Ext kisa";
			if (p[i] == 0x00 && p[i + 1] == 0x37 && p[i + 2] == 0x2a) {
				/* WFA WSC 2.0 */
			} else if (p[i] == 0x00 && p[i + 1] == 0x01 && p[i + 2] == 0x37) {
				/* MS-MICE (OUI 00:01:37): yalniz 0x2001 (Capability 1B) ve 0x2002 (Host Name ASCII noktasiz) */
				unsigned int j = 3;

				while (j < l) {
					unsigned int st, sl, k;

					if (j + 4 > l)
						return "MS-MICE TLV kesik";
					st = kk_p2p_be16(p + i + j);
					sl = kk_p2p_be16(p + i + j + 2);
					j += 4;
					if (j + sl > l)
						return "MS-MICE TLV boy asimi";
					if (st == 0x2001) {
						if (sl != 1 || p[i + j] != KK_P2P_E1B_MICE_CAP)
							return "MS-MICE Capability 0x05 (v1, sifresiz) degil";
					} else if (st == 0x2002) {
						if (sl == 0 || sl > 32)
							return "MS-MICE Host Name boy";
						for (k = 0; k < sl; k++) {
							unsigned char c = p[i + j + k];
							int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
								 (c >= '0' && c <= '9') || c == '-';
							if (!ok)
								return "MS-MICE Host Name gecersiz karakter";
						}
					} else {
						return "MS-MICE bilinmeyen alt oznitelik";
					}
					j += sl;
				}
			} else {
				return "WSC Vendor Ext izinli OUI degil";
			}
			break;
		}
		case 0x1021:	/* Manufacturer */
		case 0x1023:	/* Model Name */
			if (l != KK_P2P_E1B_AD_LEN || memcmp(p + i, KK_P2P_E1B_AD, KK_P2P_E1B_AD_LEN))
				return "WSC uretici/model 'Kara Kutu' degil";
			break;
		case 0x1042:	/* Serial Number (yalniz sabit uydurma '0001') */
			if (l != 4 || memcmp(p + i, "0001", 4))
				return "WSC seri sabit uydurma degil";
			break;
		case 0x104a: case 0x1044: case 0x103b: case 0x1047:
		case 0x1024: case 0x1054: case 0x1008:
			break;
		default:
			return "WSC bilinmeyen oznitelik";
		}
		i += l;
	}
	return NULL;
}

static inline const char *kk_p2p_e1b_p2p_dogrula(const unsigned char *p, unsigned int n, int *ad_ok)
{
	unsigned int i = 0;

	while (i < n) {
		unsigned int id, l;

		if (i + 3 > n)
			return "P2P attr kesik";
		id = p[i];
		l = kk_p2p_le16(p + i + 1);
		i += 3;
		if (i + l > n)
			return "P2P attr boy asimi";
		if (id == 0x02) {	/* P2P Capability */
			if (l != 2)
				return "P2P Capability boy 2 degil";
		} else if (id == 0x06) {	/* Listen Channel */
			if (l != 5 || !kk_p2p_e1b_kanal_ok(p[i + 4]))
				return "P2P Listen Channel 1/6/11 disi";
		} else if (id == 0x0d) {	/* P2P Device Info */
			unsigned int sec, off;

			if (l < 21)
				return "P2P Device Info kisa";
			sec = p[i + 16];
			off = 17 + 8 * sec;
			if (off + 4 > l)
				return "P2P Device Info ad ofseti";
			if (kk_p2p_be16(p + i + off) != 0x1011 ||
			    kk_p2p_be16(p + i + off + 2) != KK_P2P_E1B_AD_LEN ||
			    off + 4 + KK_P2P_E1B_AD_LEN != l ||
			    memcmp(p + i + off + 4, KK_P2P_E1B_AD, KK_P2P_E1B_AD_LEN))
				return "P2P Device Name 'Kara Kutu' degil";
			*ad_ok |= 2;
		} else {
			return "P2P izinli olmayan oznitelik";
		}
		i += l;
	}
	return NULL;
}

static inline const char *kk_p2p_e1b_wfd_dogrula(const unsigned char *p, unsigned int n)
{
	unsigned int i = 0;
	int dev_info = 0;

	while (i < n) {
		unsigned int id, l;

		if (i + 3 > n)
			return "WFD subelem kesik";
		id = p[i];
		l = kk_p2p_be16(p + i + 1);
		i += 3;
		if (i + l > n)
			return "WFD subelem boy asimi";
		if (id == 0x00) {	/* WFD Device Information */
			if (l != 6)
				return "WFD Device Info boy 6 degil";
			if ((p[i + 1] & 0x03) != 0x01)
				return "WFD Primary Sink degil";
			dev_info = 1;
		} else {
			return "WFD izinli olmayan alt oge";
		}
		i += l;
	}
	return dev_info ? NULL : "WFD Device Info eksik";
}

/* Tek bir 0xDD vendor IE govdesini (OUI 3B + type 1B + yuk) dogrular */
static inline const char *kk_p2p_e1b_vendor_tek(const unsigned char *v, unsigned int vl,
						int *p2p_ok, int *wfd_ok, int *wsc_var, int *ad_ok)
{
	const char *r;

	if (vl < 4)
		return "vendor IE kisa";
	if (v[0] == 0x00 && v[1] == 0x50 && v[2] == 0xf2 && v[3] == 0x04) {
		*wsc_var = 1;
		return kk_p2p_e1b_wsc_dogrula(v + 4, vl - 4, ad_ok);
	}
	if (v[0] == 0x50 && v[1] == 0x6f && v[2] == 0x9a && v[3] == 0x09) {
		r = kk_p2p_e1b_p2p_dogrula(v + 4, vl - 4, ad_ok);
		if (!r)
			*p2p_ok = 1;
		return r;
	}
	if (v[0] == 0x50 && v[1] == 0x6f && v[2] == 0x9a && v[3] == 0x0a) {
		r = kk_p2p_e1b_wfd_dogrula(v + 4, vl - 4);
		if (!r)
			*wfd_ok = 1;
		return r;
	}
	return "vendor IE izinli OUI (WSC/P2P/WFD) degil";
}

/* cfg 314 tip 2 (OAL_APP_PROBE_RSP_IE) yuk dogrulamasi: yalniz 0xDD WSC+P2P+WFD zinciri */
static inline const char *kk_p2p_e1b_app_ie_dogrula(const unsigned char *ie, unsigned int n)
{
	unsigned int i = 0;
	int p2p_ok = 0, wfd_ok = 0, wsc_var = 0, ad_ok = 0;

	if (!ie || n == 0 || n > KK_P2P_E1B_APP_IE_MAX)
		return "APP_IE boy gecersiz";
	while (i < n) {
		unsigned int id, l;
		const char *r;

		if (i + 2 > n)
			return "APP_IE TLV kesik";
		id = ie[i]; l = ie[i + 1];
		i += 2;
		if (i + l > n)
			return "APP_IE TLV boy asimi";
		if (id != 0xdd)
			return "APP_IE 0xDD disi IE";
		r = kk_p2p_e1b_vendor_tek(ie + i, l, &p2p_ok, &wfd_ok, &wsc_var, &ad_ok);
		if (r)
			return r;
		i += l;
	}
	if (!p2p_ok || !wfd_ok)
		return "APP_IE P2P veya WFD eksik";
	if (!(ad_ok & 2) || (wsc_var && !(ad_ok & 1)))
		return "APP_IE aygit adi 'Kara Kutu' eksik";
	return NULL;
}

/* WCTX 8 Probe Response govde dogrulamasi (12 B sabit baslik + IE'ler) */
static inline const char *kk_p2p_e1b_prbrsp_dogrula(const unsigned char *g, unsigned int gl, int bek_ch)
{
	unsigned int i = 12;
	int ssid_ok = 0, rates_ok = 0, ds_ok = 0, p2p_ok = 0, wfd_ok = 0, wsc_var = 0, ad_ok = 0;

	if (!g || gl < 12 || !kk_p2p_e1b_kanal_ok((unsigned int)bek_ch))
		return "PROBE_RSP govde/kanal gecersiz";
	while (i < gl) {
		unsigned int id, l;
		const char *r;

		if (i + 2 > gl)
			return "PROBE_RSP IE kesik";
		id = g[i]; l = g[i + 1];
		i += 2;
		if (i + l > gl)
			return "PROBE_RSP IE boy asimi";
		if (id == 0x00) {
			if (l != 7 || memcmp(g + i, "DIRECT-", 7))
				return "PROBE_RSP SSID 'DIRECT-' degil";
			ssid_ok = 1;
		} else if (id == 0x01) {
			if (l == 0 || l > 8)
				return "PROBE_RSP Supported Rates boy";
			rates_ok = 1;
		} else if (id == 0x03) {
			if (l != 1 || g[i] != (unsigned char)bek_ch)
				return "PROBE_RSP DS kanal uyusmuyor";
			ds_ok = 1;
		} else if (id == 0x32) {
			if (l == 0 || l > 8)
				return "PROBE_RSP Ext Rates boy";
		} else if (id == 0xdd) {
			r = kk_p2p_e1b_vendor_tek(g + i, l, &p2p_ok, &wfd_ok, &wsc_var, &ad_ok);
			if (r)
				return r;
		} else {
			return "PROBE_RSP izinli olmayan IE";
		}
		i += l;
	}
	if (!ssid_ok || !rates_ok || !ds_ok)
		return "PROBE_RSP SSID/Rates/DS eksik";
	if (!p2p_ok || !wfd_ok)
		return "PROBE_RSP P2P veya WFD IE eksik";
	if (!(ad_ok & 2) || (wsc_var && !(ad_ok & 1)))
		return "PROBE_RSP aygit adi 'Kara Kutu' eksik";
	return NULL;
}

static inline void kk_e1b_put_be16(unsigned char *p, unsigned int v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)(v & 0xff); }
static inline void kk_e1b_put_le16(unsigned char *p, unsigned int v) { p[0] = (unsigned char)(v & 0xff); p[1] = (unsigned char)(v >> 8); }

/* Bizim deterministik WSC(MS-MICE) + P2P + WFD IE zincirini uretir (toplam 214 B). */
static inline unsigned int kk_p2p_e1b_ie_uret(unsigned char *out, unsigned int max_len,
					      const unsigned char *p2p_mac, unsigned char ch)
{
	static const unsigned char uuid_e[16] = {
		'K','a','r','a','K','u','t','u','-','M','I','C','E',0x00,0x00,0x01
	};
	static const unsigned char dev_type[8] = { 0x00, 0x07, 0x00, 0x50, 0xf2, 0x04, 0x00, 0x01 };
	unsigned int n = 0, s0;

	if (!out || !p2p_mac || max_len < 224 || !kk_p2p_e1b_kanal_ok(ch))
		return 0;

	/* 1. WSC IE (0xDD, OUI 00:50:F2:04) + MS-MICE Vendor Extension (OUI 00:01:37) */
	out[n++] = 0xdd;
	s0 = n++;
	out[n++] = 0x00; out[n++] = 0x50; out[n++] = 0xf2; out[n++] = 0x04;
	/* Version 0x104A = 0x10 */
	kk_e1b_put_be16(out + n, 0x104a); kk_e1b_put_be16(out + n + 2, 1); out[n + 4] = 0x10; n += 5;
	/* WPS State 0x1044 = 0x01 (Not Configured) */
	kk_e1b_put_be16(out + n, 0x1044); kk_e1b_put_be16(out + n + 2, 1); out[n + 4] = 0x01; n += 5;
	/* Response Type 0x103B = 0x01 (Enrollee Info Only) */
	kk_e1b_put_be16(out + n, 0x103b); kk_e1b_put_be16(out + n + 2, 1); out[n + 4] = 0x01; n += 5;
	/* UUID-E 0x1047 (16 B sabit uydurma) */
	kk_e1b_put_be16(out + n, 0x1047); kk_e1b_put_be16(out + n + 2, 16); memcpy(out + n + 4, uuid_e, 16); n += 20;
	/* Manufacturer 0x1021 */
	kk_e1b_put_be16(out + n, 0x1021); kk_e1b_put_be16(out + n + 2, KK_P2P_E1B_AD_LEN);
	memcpy(out + n + 4, KK_P2P_E1B_AD, KK_P2P_E1B_AD_LEN); n += 4 + KK_P2P_E1B_AD_LEN;
	/* Model Name 0x1023 */
	kk_e1b_put_be16(out + n, 0x1023); kk_e1b_put_be16(out + n + 2, KK_P2P_E1B_AD_LEN);
	memcpy(out + n + 4, KK_P2P_E1B_AD, KK_P2P_E1B_AD_LEN); n += 4 + KK_P2P_E1B_AD_LEN;
	/* Model Number 0x1024 */
	kk_e1b_put_be16(out + n, 0x1024); kk_e1b_put_be16(out + n + 2, 2); out[n + 4] = 'E'; out[n + 5] = '1'; n += 6;
	/* Serial Number 0x1042 (sabit uydurma, gercek seri yok) */
	kk_e1b_put_be16(out + n, 0x1042); kk_e1b_put_be16(out + n + 2, 4); memcpy(out + n + 4, "0001", 4); n += 8;
	/* Primary Device Type 0x1054 (Displays / TV) */
	kk_e1b_put_be16(out + n, 0x1054); kk_e1b_put_be16(out + n + 2, 8); memcpy(out + n + 4, dev_type, 8); n += 12;
	/* Device Name 0x1011 = "Kara Kutu" */
	kk_e1b_put_be16(out + n, 0x1011); kk_e1b_put_be16(out + n + 2, KK_P2P_E1B_AD_LEN);
	memcpy(out + n + 4, KK_P2P_E1B_AD, KK_P2P_E1B_AD_LEN); n += 4 + KK_P2P_E1B_AD_LEN;
	/* Config Methods 0x1008 = Display (0x0008) | PBC (0x0080) */
	kk_e1b_put_be16(out + n, 0x1008); kk_e1b_put_be16(out + n + 2, 2); kk_e1b_put_be16(out + n + 4, 0x0088); n += 6;
	/* WFA WSC 2.0 Vendor Extension (OUI 00:37:2A, Version2=0x20) */
	kk_e1b_put_be16(out + n, 0x1049); kk_e1b_put_be16(out + n + 2, 6);
	out[n + 4] = 0x00; out[n + 5] = 0x37; out[n + 6] = 0x2a; out[n + 7] = 0x00; out[n + 8] = 0x01; out[n + 9] = 0x20; n += 10;
	/* MS-MICE Vendor Extension (OUI 00:01:37): 0x2001 Capability=0x05 (MICE v1, A=1), 0x2002 HostName="kara-kutu" */
	kk_e1b_put_be16(out + n, 0x1049); kk_e1b_put_be16(out + n + 2, 3 + 5 + 4 + KK_P2P_E1B_HOST_LEN);
	out[n + 4] = 0x00; out[n + 5] = 0x01; out[n + 6] = 0x37; n += 7;
	kk_e1b_put_be16(out + n, 0x2001); kk_e1b_put_be16(out + n + 2, 1); out[n + 4] = KK_P2P_E1B_MICE_CAP; n += 5;
	kk_e1b_put_be16(out + n, 0x2002); kk_e1b_put_be16(out + n + 2, KK_P2P_E1B_HOST_LEN);
	memcpy(out + n + 4, KK_P2P_E1B_HOST, KK_P2P_E1B_HOST_LEN); n += 4 + KK_P2P_E1B_HOST_LEN;
	out[s0] = (unsigned char)(n - s0 - 1);

	/* 2. WFA P2P IE (0xDD, OUI 50:6F:9A:09): Capability + Device Info ("Kara Kutu") + Listen Channel */
	out[n++] = 0xdd;
	s0 = n++;
	out[n++] = 0x50; out[n++] = 0x6f; out[n++] = 0x9a; out[n++] = 0x09;
	/* Attr 0x02 P2P Capability (Service Discovery | Concurrent | Invitation) */
	out[n++] = 0x02; kk_e1b_put_le16(out + n, 2); n += 2;
	out[n++] = 0x25; out[n++] = 0x00;
	/* Attr 0x0D P2P Device Info */
	out[n++] = 0x0d; kk_e1b_put_le16(out + n, 6 + 2 + 8 + 1 + 4 + KK_P2P_E1B_AD_LEN); n += 2;
	memcpy(out + n, p2p_mac, 6); n += 6;
	kk_e1b_put_be16(out + n, 0x0088); n += 2;
	memcpy(out + n, dev_type, 8); n += 8;
	out[n++] = 0x00;	/* secondary device types = 0 */
	kk_e1b_put_be16(out + n, 0x1011); kk_e1b_put_be16(out + n + 2, KK_P2P_E1B_AD_LEN);
	memcpy(out + n + 4, KK_P2P_E1B_AD, KK_P2P_E1B_AD_LEN); n += 4 + KK_P2P_E1B_AD_LEN;
	/* Attr 0x06 Listen Channel (TR, opclass 81, ch) */
	out[n++] = 0x06; kk_e1b_put_le16(out + n, 5); n += 2;
	out[n++] = 'T'; out[n++] = 'R'; out[n++] = 0x04; out[n++] = 0x51; out[n++] = ch;
	out[s0] = (unsigned char)(n - s0 - 1);

	/* 3. WFA WFD IE (0xDD, OUI 50:6F:9A:0A): Primary Sink + Session Available, port 7236, 50 Mbps */
	out[n++] = 0xdd;
	s0 = n++;
	out[n++] = 0x50; out[n++] = 0x6f; out[n++] = 0x9a; out[n++] = 0x0a;
	out[n++] = 0x00; kk_e1b_put_be16(out + n, 6); n += 2;
	kk_e1b_put_be16(out + n, 0x0011);	/* Primary Sink (1) | Session Available (0x10) */
	kk_e1b_put_be16(out + n + 2, 7236);	/* RTSP control port */
	kk_e1b_put_be16(out + n + 4, 50);	/* max throughput (Mbps) */
	n += 6;
	out[s0] = (unsigned char)(n - s0 - 1);

	return n;
}

#endif /* KK_P2P_E1B_H */
