/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G136 (MS-MICE E2): yalniz kendi adimiz icin mDNS (RFC 6762 / 6763) yanit/duyuru
 * dogrulayicisi ve paket ureticisi. Saf C (cekirdek basligi gerektirmez): hem ndo_start_xmit
 * (kk_m3c.c) hem HCC TX kapisi (kk_m3b_tx_liste.h) hem de birim testleri ve kullanici alani
 * ayni kurallari birebir uygular. IP/MAC/kimlik gunluge basilmaz.
 */
#ifndef KK_MICE_MDNS_H
#define KK_MICE_MDNS_H

#define KK_MICE_MDNS_PORT	5353u
#define KK_MICE_TCP_PORT	7250u
#define KK_MICE_MDNS_IP_MAX	512u
#define KK_MICE_MDNS_MAX_SN	4u
#define KK_MICE_MDNS_TTL_MAX	4500u

#define KK_MICE_MDNS_HOST	"kara-kutu.local"
#define KK_MICE_MDNS_SVC	"_display._tcp.local"
#define KK_MICE_MDNS_INST	"kara kutu._display._tcp.local"
#define KK_MICE_MDNS_TXT	"container_id={4b617261-" "4b75-7475-4d49-434500000001}"
#define KK_MICE_MDNS_TXT_LEN	51u

static inline unsigned int kk_mdns_be16(const unsigned char *p)
{
	return ((unsigned int)p[0] << 8) | p[1];
}

static inline unsigned int kk_mdns_be32(const unsigned char *p)
{
	return ((unsigned int)p[0] << 24) | ((unsigned int)p[1] << 16) |
	       ((unsigned int)p[2] << 8) | p[3];
}

static inline void kk_mdns_put16(unsigned char *p, unsigned int v)
{
	p[0] = (unsigned char)((v >> 8) & 0xffu);
	p[1] = (unsigned char)(v & 0xffu);
}

static inline void kk_mdns_put32(unsigned char *p, unsigned int v)
{
	p[0] = (unsigned char)((v >> 24) & 0xffu);
	p[1] = (unsigned char)((v >> 16) & 0xffu);
	p[2] = (unsigned char)((v >> 8) & 0xffu);
	p[3] = (unsigned char)(v & 0xffu);
}

static inline int kk_mdns_mac_ok(const unsigned char *mac)
{
	return mac && mac[0] == 0x01 && mac[1] == 0x00 && mac[2] == 0x5e &&
	       mac[3] == 0x00 && mac[4] == 0x00 && mac[5] == 0xfb;
}

static inline int kk_mdns_ad_esit(const char *a, const char *b)
{
	while (*a && *b) {
		if (*a != *b)
			return 0;
		a++;
		b++;
	}
	return *a == '\0' && *b == '\0';
}

/* DNS tel adini kucuk harfli nokta-ayri dizgeye cozer; yalniz geriye sicrama (<= 4). */
static inline int kk_mice_dns_ad_oku(const unsigned char *dns, unsigned int dlen,
				     unsigned int *pos, char *out, unsigned int out_max)
{
	unsigned int cur = *pos, end_pos = 0, olen = 0;
	int jumped = 0, hops = 0;

	if (!dns || !pos || !out || out_max < 2)
		return -1;
	for (;;) {
		unsigned int c;

		if (cur >= dlen)
			return -1;
		c = dns[cur];
		if (c == 0) {
			if (!jumped)
				end_pos = cur + 1;
			out[olen] = '\0';
			*pos = end_pos;
			return (int)olen;
		}
		if ((c & 0xc0u) == 0xc0u) {
			unsigned int ptr;

			if (cur + 1 >= dlen)
				return -1;
			ptr = ((c & 0x3fu) << 8) | dns[cur + 1];
			if (ptr < 12u || ptr >= cur || ++hops > 4)
				return -1;
			if (!jumped) {
				end_pos = cur + 2;
				jumped = 1;
			}
			cur = ptr;
			continue;
		}
		if ((c & 0xc0u) != 0)
			return -1;
		cur++;
		if (cur + c > dlen)
			return -1;
		if (olen > 0) {
			if (olen + 1 >= out_max)
				return -1;
			out[olen++] = '.';
		}
		if (olen + c >= out_max)
			return -1;
		while (c--) {
			unsigned char ch = dns[cur++];

			if (ch < 0x20 || ch > 0x7e || ch == '.')
				return -1;
			if (ch >= 'A' && ch <= 'Z')
				ch = (unsigned char)(ch + 32);
			out[olen++] = (char)ch;
		}
	}
}

/* Yalniz bizim mDNS yanit/duyuru DNS govdemizi dogrular; NULL = izin. */
static inline const char *kk_mice_mdns_dns_dogrula(const unsigned char *dns, unsigned int dlen,
						   const unsigned char wlan_ip[4])
{
	unsigned int flags, qd, an, ns, ar, tot, i, pos = 12;

	if (!dns || !wlan_ip || dlen < 12u || dlen > KK_MICE_MDNS_IP_MAX - 28u)
		return "mDNS DNS boy gecersiz";
	flags = kk_mdns_be16(dns + 2);
	if (flags != 0x8400u)
		return "mDNS DNS bayraklari QR=1/AA=1 yanit degil";
	qd = kk_mdns_be16(dns + 4);
	an = kk_mdns_be16(dns + 6);
	ns = kk_mdns_be16(dns + 8);
	ar = kk_mdns_be16(dns + 10);
	if (qd != 0 || ns != 0)
		return "mDNS DNS QD/NS sifir degil";
	if (an == 0 || an > 4u || ar > 3u || an + ar > 6u)
		return "mDNS DNS kayit sayisi disi";
	tot = an + ar;
	for (i = 0; i < tot; i++) {
		char owner[64], target[64];
		unsigned int rtype, rclass, ttl, rdlen, rpos;

		if (kk_mice_dns_ad_oku(dns, dlen, &pos, owner, sizeof(owner)) < 0)
			return "mDNS RR sahip adi gecersiz";
		if (pos + 10u > dlen)
			return "mDNS RR baslik kesik";
		rtype = kk_mdns_be16(dns + pos);
		rclass = kk_mdns_be16(dns + pos + 2);
		ttl = kk_mdns_be32(dns + pos + 4);
		rdlen = kk_mdns_be16(dns + pos + 8);
		pos += 10u;
		if (pos + rdlen > dlen)
			return "mDNS RR veri boy asimi";
		if ((rclass & 0x7fffu) != 1u)
			return "mDNS RR sinif IN degil";
		if (ttl > KK_MICE_MDNS_TTL_MAX)
			return "mDNS RR TTL asimi";

		if (rtype == 1u) {	/* A */
			if (!kk_mdns_ad_esit(owner, KK_MICE_MDNS_HOST))
				return "mDNS A sahip kara-kutu.local degil";
			if (rdlen != 4u)
				return "mDNS A rdlen 4 degil";
			if (memcmp(dns + pos, wlan_ip, 4) != 0)
				return "mDNS A IP wlan0 adresi degil";
		} else if (rtype == 12u) {	/* PTR */
			if (rclass != 1u)
				return "mDNS PTR cache-flush yasak";
			if (!kk_mdns_ad_esit(owner, KK_MICE_MDNS_SVC))
				return "mDNS PTR sahip _display._tcp.local degil";
			rpos = pos;
			if (kk_mice_dns_ad_oku(dns, dlen, &rpos, target, sizeof(target)) < 0 || rpos != pos + rdlen)
				return "mDNS PTR hedef adi gecersiz";
			if (!kk_mdns_ad_esit(target, KK_MICE_MDNS_INST))
				return "mDNS PTR hedef Kara Kutu degil";
		} else if (rtype == 33u) {	/* SRV */
			if (!kk_mdns_ad_esit(owner, KK_MICE_MDNS_INST))
				return "mDNS SRV sahip Kara Kutu degil";
			if (rdlen < 7u)
				return "mDNS SRV kisa";
			if (kk_mdns_be16(dns + pos) != 0 || kk_mdns_be16(dns + pos + 2) != 0 ||
			    kk_mdns_be16(dns + pos + 4) != KK_MICE_TCP_PORT)
				return "mDNS SRV oncelik/port 7250 degil";
			rpos = pos + 6u;
			if (kk_mice_dns_ad_oku(dns, dlen, &rpos, target, sizeof(target)) < 0 || rpos != pos + rdlen)
				return "mDNS SRV hedef adi gecersiz";
			if (!kk_mdns_ad_esit(target, KK_MICE_MDNS_HOST))
				return "mDNS SRV hedef kara-kutu.local degil";
		} else if (rtype == 16u) {	/* TXT */
			if (!kk_mdns_ad_esit(owner, KK_MICE_MDNS_INST))
				return "mDNS TXT sahip Kara Kutu degil";
			if (rdlen != 1u + KK_MICE_MDNS_TXT_LEN || dns[pos] != KK_MICE_MDNS_TXT_LEN ||
			    memcmp(dns + pos + 1, KK_MICE_MDNS_TXT, KK_MICE_MDNS_TXT_LEN) != 0)
				return "mDNS TXT container_id sabit degil";
		} else {
			return "mDNS izinli olmayan RR tipi";
		}
		pos += rdlen;
	}
	if (pos != dlen)
		return "mDNS DNS artik bayt";
	return NULL;
}

/* Tam IPv4 + UDP + mDNS paketini (dst_mac + l3) dogrular; NULL = izin. */
static inline const char *kk_mice_mdns_ipv4_dogrula(const unsigned char *dst_mac,
						    const unsigned char *l3, unsigned int n,
						    const unsigned char wlan_ip[4])
{
	unsigned int tot_len, ulen;

	if (!kk_mdns_mac_ok(dst_mac))
		return "mDNS hedef MAC 01:00:5E:" "00:00:FB degil";
	if (!l3 || !wlan_ip || n < 40u)
		return "mDNS IPv4 kisa";
	if (l3[0] != 0x45u)
		return "mDNS IPv4 v4/ihl=20 degil";
	tot_len = kk_mdns_be16(l3 + 2);
	if (tot_len < 40u || tot_len > KK_MICE_MDNS_IP_MAX || tot_len > n)
		return "mDNS IPv4 tot_len gecersiz";
	if ((kk_mdns_be16(l3 + 6) & 0x3fffu) != 0)
		return "mDNS IPv4 parca yasak";
	if (l3[8] != 255u)
		return "mDNS IPv4 TTL 255 degil";
	if (l3[9] != 17u)
		return "mDNS IPv4 UDP degil";
	if (memcmp(l3 + 12, wlan_ip, 4) != 0)
		return "mDNS IPv4 kaynak wlan0 adresi degil";
	if (l3[16] != 224u || l3[17] != 0u || l3[18] != 0u || l3[19] != 251u)
		return "mDNS IPv4 hedef 224.0.0.251 degil";
	if (kk_mdns_be16(l3 + 20) != KK_MICE_MDNS_PORT || kk_mdns_be16(l3 + 22) != KK_MICE_MDNS_PORT)
		return "mDNS UDP 5353->5353 degil";
	ulen = kk_mdns_be16(l3 + 24);
	if (ulen < 20u || 20u + ulen != tot_len)
		return "mDNS UDP uzunluk tutarsiz";
	return kk_mice_mdns_dns_dogrula(l3 + 28, ulen - 8u, wlan_ip);
}

/* Yardimci: DNS etiket dizisi yazar (nokta-ayri ASCII -> tel bicimi) */
static inline unsigned int kk_mdns_ad_yaz(unsigned char *out, unsigned int max_len, const char *ad)
{
	unsigned int o = 0;

	while (*ad) {
		const char *p = ad;
		unsigned int ll = 0;

		while (*p && *p != '.') { p++; ll++; }
		if (ll == 0 || ll > 63u || o + 1u + ll >= max_len)
			return 0;
		out[o++] = (unsigned char)ll;
		memcpy(out + o, ad, ll);
		o += ll;
		ad = *p ? p + 1 : p;
	}
	if (o >= max_len)
		return 0;
	out[o++] = 0;
	return o;
}

/* Bizim deterministik mDNS yanit/duyuru DNS govdemizi uretir (PTR+SRV+TXT+A; ttl=0 veda). */
static inline unsigned int kk_mice_mdns_dns_uret(unsigned char *out, unsigned int max_len,
						 const unsigned char wlan_ip[4], unsigned int ttl,
						 int tam_servis)
{
	unsigned int n = 12u, l, r0;

	if (!out || !wlan_ip || max_len < 300u)
		return 0;
	memset(out, 0, 12u);
	kk_mdns_put16(out + 2, 0x8400u);
	kk_mdns_put16(out + 6, tam_servis ? 4u : 1u);

	if (tam_servis) {
		/* 1. PTR: _display._tcp.local -> Kara Kutu._display._tcp.local */
		l = kk_mdns_ad_yaz(out + n, max_len - n, "_display._tcp.local");
		if (!l || n + l + 10u >= max_len) return 0;
		n += l;
		kk_mdns_put16(out + n, 12u); kk_mdns_put16(out + n + 2, 1u); kk_mdns_put32(out + n + 4, ttl);
		r0 = n + 8u; n += 10u;
		l = kk_mdns_ad_yaz(out + n, max_len - n, "Kara Kutu._display._tcp.local");
		if (!l) return 0;
		kk_mdns_put16(out + r0, l); n += l;

		/* 2. SRV: Kara Kutu._display._tcp.local -> port 7250, kara-kutu.local */
		l = kk_mdns_ad_yaz(out + n, max_len - n, "Kara Kutu._display._tcp.local");
		if (!l || n + l + 16u >= max_len) return 0;
		n += l;
		kk_mdns_put16(out + n, 33u); kk_mdns_put16(out + n + 2, 0x8001u); kk_mdns_put32(out + n + 4, ttl);
		r0 = n + 8u; n += 10u;
		kk_mdns_put16(out + n, 0u); kk_mdns_put16(out + n + 2, 0u); kk_mdns_put16(out + n + 4, KK_MICE_TCP_PORT);
		n += 6u;
		l = kk_mdns_ad_yaz(out + n, max_len - n, "kara-kutu.local");
		if (!l) return 0;
		kk_mdns_put16(out + r0, 6u + l); n += l;

		/* 3. TXT: Kara Kutu._display._tcp.local -> container_id={...} */
		l = kk_mdns_ad_yaz(out + n, max_len - n, "Kara Kutu._display._tcp.local");
		if (!l || n + l + 11u + KK_MICE_MDNS_TXT_LEN > max_len) return 0;
		n += l;
		kk_mdns_put16(out + n, 16u); kk_mdns_put16(out + n + 2, 0x8001u); kk_mdns_put32(out + n + 4, ttl);
		kk_mdns_put16(out + n + 8, 1u + KK_MICE_MDNS_TXT_LEN);
		n += 10u;
		out[n++] = (unsigned char)KK_MICE_MDNS_TXT_LEN;
		memcpy(out + n, KK_MICE_MDNS_TXT, KK_MICE_MDNS_TXT_LEN);
		n += KK_MICE_MDNS_TXT_LEN;
	}

	/* 4 (veya tek). A: kara-kutu.local -> wlan_ip */
	l = kk_mdns_ad_yaz(out + n, max_len - n, "kara-kutu.local");
	if (!l || n + l + 14u > max_len) return 0;
	n += l;
	kk_mdns_put16(out + n, 1u); kk_mdns_put16(out + n + 2, 0x8001u); kk_mdns_put32(out + n + 4, ttl);
	kk_mdns_put16(out + n + 8, 4u);
	n += 10u;
	memcpy(out + n, wlan_ip, 4u);
	n += 4u;
	return n;
}

static inline unsigned short kk_mdns_cks(const unsigned char *p, unsigned int len)
{
	unsigned int sum = 0, i;

	for (i = 0; i + 1 < len; i += 2)
		sum += ((unsigned int)p[i] << 8) | p[i + 1];
	if (len & 1)
		sum += (unsigned int)p[len - 1] << 8;
	while (sum >> 16)
		sum = (sum & 0xffffu) + (sum >> 16);
	return (unsigned short)(~sum & 0xffffu);
}

static inline unsigned short kk_mdns_udp_cks(const unsigned char src[4], const unsigned char dst[4],
					     const unsigned char *udp, unsigned int ulen)
{
	unsigned int sum = 0, i;

	sum += ((unsigned int)src[0] << 8) | src[1];
	sum += ((unsigned int)src[2] << 8) | src[3];
	sum += ((unsigned int)dst[0] << 8) | dst[1];
	sum += ((unsigned int)dst[2] << 8) | dst[3];
	sum += 17u;
	sum += ulen;
	for (i = 0; i + 1 < ulen; i += 2)
		sum += ((unsigned int)udp[i] << 8) | udp[i + 1];
	if (ulen & 1)
		sum += (unsigned int)udp[ulen - 1] << 8;
	while (sum >> 16)
		sum = (sum & 0xffffu) + (sum >> 16);
	sum = ~sum & 0xffffu;
	return (unsigned short)(sum ? sum : 0xffffu);
}

/* Tam IPv4+UDP+mDNS paketi (AF_PACKET SOCK_DGRAM ETH_P_IP icin) uretir. */
static inline unsigned int kk_mice_mdns_ipv4_uret(unsigned char *out, unsigned int max_len,
						  const unsigned char wlan_ip[4], unsigned int ttl,
						  int tam_servis)
{
	static const unsigned char daddr[4] = { 224, 0, 0, 251 };
	unsigned int dlen, ulen, tot;

	if (!out || max_len < KK_MICE_MDNS_IP_MAX)
		return 0;
	dlen = kk_mice_mdns_dns_uret(out + 28u, max_len - 28u, wlan_ip, ttl, tam_servis);
	if (!dlen || 28u + dlen > KK_MICE_MDNS_IP_MAX)
		return 0;
	ulen = 8u + dlen;
	tot = 20u + ulen;
	memset(out, 0, 28u);
	out[0] = 0x45u;
	kk_mdns_put16(out + 2, tot);
	out[8] = 255u;
	out[9] = 17u;
	memcpy(out + 12, wlan_ip, 4u);
	memcpy(out + 16, daddr, 4u);
	kk_mdns_put16(out + 10, kk_mdns_cks(out, 20u));
	kk_mdns_put16(out + 20, KK_MICE_MDNS_PORT);
	kk_mdns_put16(out + 22, KK_MICE_MDNS_PORT);
	kk_mdns_put16(out + 24, ulen);
	kk_mdns_put16(out + 26, kk_mdns_udp_cks(wlan_ip, daddr, out + 20u, ulen));
	return tot;
}

#endif /* KK_MICE_MDNS_H */
