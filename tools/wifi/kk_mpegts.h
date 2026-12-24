/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G138 (MS-MICE E3): RTP (RFC 3550) + MPEG-2 TS (PAT/PMT/PES) ayristirici.
 * WFD v1.1 RTP/MP2T (PT=33, 188 B paketler) akisindan H.264 Annex-B erisim birimlerini (AU)
 * cikarir. Ham TS dosyasi girisi de desteklenir. Hicbir kimlik/adres basmaz.
 */
#ifndef KK_MPEGTS_H
#define KK_MPEGTS_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define KK_TS_PKT_BOY		188u
#define KK_TS_AU_AZAMI		(512u * 1024u)
#define KK_WFD_VIDEO_PID	0x1011u

typedef void (*kk_ts_au_cb)(const uint8_t *au, size_t len, void *ctx);

struct kk_ts_coz {
	uint16_t pmt_pid;
	uint16_t vid_pid;
	int pmt_var;
	int vid_var;

	int rtp_seq_var;
	uint16_t rtp_son_seq;

	uint8_t au[KK_TS_AU_AZAMI];
	size_t au_n;
	int au_aktif;
	int au_tasti;

	unsigned long rtp_pkt;
	unsigned long rtp_bayt;
	unsigned long rtp_kayip;
	unsigned long rtp_hata;
	unsigned long ts_pkt;
	unsigned long ts_hata;
	unsigned long pes_au;

	kk_ts_au_cb cb;
	void *cb_ctx;
};

static inline void kk_ts_baslat(struct kk_ts_coz *c, kk_ts_au_cb cb, void *ctx)
{
	memset(c, 0, sizeof(*c));
	c->cb = cb;
	c->cb_ctx = ctx;
}

static inline void kk_ts_au_bosalt(struct kk_ts_coz *c)
{
	if (c->au_aktif && !c->au_tasti && c->au_n >= 4u) {
		c->pes_au++;
		if (c->cb)
			c->cb(c->au, c->au_n, c->cb_ctx);
	}
	c->au_n = 0;
	c->au_aktif = 0;
	c->au_tasti = 0;
}

static inline void kk_ts_pat_isle(struct kk_ts_coz *c, const uint8_t *p, size_t n, int pusi)
{
	size_t off = 0, sec_len, end, i;

	if (!pusi || n < 1u)
		return;
	off = 1u + p[0]; /* pointer_field */
	if (off + 8u > n || p[off] != 0x00u)
		return;
	sec_len = (size_t)(((p[off + 1] & 0x0fu) << 8) | p[off + 2]);
	end = off + 3u + sec_len;
	if (end > n)
		end = n;
	if (end < off + 12u)
		return;
	end -= 4u; /* CRC32 */
	for (i = off + 8u; i + 4u <= end; i += 4u) {
		uint16_t prog = (uint16_t)(((uint16_t)p[i] << 8) | p[i + 1]);
		uint16_t pid = (uint16_t)(((p[i + 2] & 0x1fu) << 8) | p[i + 3]);

		if (prog != 0u && pid != 0u) {
			c->pmt_pid = pid;
			c->pmt_var = 1;
			return;
		}
	}
}

static inline void kk_ts_pmt_isle(struct kk_ts_coz *c, const uint8_t *p, size_t n, int pusi)
{
	size_t off, sec_len, end, pilen, i;

	if (!pusi || n < 1u)
		return;
	off = 1u + p[0];
	if (off + 12u > n || p[off] != 0x02u)
		return;
	sec_len = (size_t)(((p[off + 1] & 0x0fu) << 8) | p[off + 2]);
	end = off + 3u + sec_len;
	if (end > n)
		end = n;
	if (end < off + 16u)
		return;
	end -= 4u; /* CRC32 */
	pilen = (size_t)(((p[off + 10] & 0x0fu) << 8) | p[off + 11]);
	i = off + 12u + pilen;
	while (i + 5u <= end) {
		uint8_t stype = p[i];
		uint16_t epid = (uint16_t)(((p[i + 1] & 0x1fu) << 8) | p[i + 2]);
		size_t esilen = (size_t)(((p[i + 3] & 0x0fu) << 8) | p[i + 4]);

		if (stype == 0x1bu) { /* H.264 / AVC */
			c->vid_pid = epid;
			c->vid_var = 1;
			return;
		}
		i += 5u + esilen;
	}
}

static inline void kk_ts_paket_isle(struct kk_ts_coz *c, const uint8_t *pkt)
{
	int pusi, afc;
	uint16_t pid;
	size_t off = 4u, plen;
	const uint8_t *pay;

	if (pkt[0] != 0x47u) {
		c->ts_hata++;
		return;
	}
	c->ts_pkt++;
	if (pkt[1] & 0x80u) { /* TEI */
		c->ts_hata++;
		return;
	}
	pusi = (pkt[1] & 0x40u) ? 1 : 0;
	pid = (uint16_t)(((pkt[1] & 0x1fu) << 8) | pkt[2]);
	afc = (pkt[3] >> 4) & 3;
	if ((afc & 1) == 0)
		return; /* payload yok */
	if (afc & 2) {
		size_t alen = pkt[4];
		off = 5u + alen;
		if (off >= KK_TS_PKT_BOY)
			return;
	}
	pay = pkt + off;
	plen = KK_TS_PKT_BOY - off;

	if (pid == 0x0000u) {
		kk_ts_pat_isle(c, pay, plen, pusi);
		return;
	}
	if (c->pmt_var && pid == c->pmt_pid) {
		kk_ts_pmt_isle(c, pay, plen, pusi);
		return;
	}
	/* PAT/PMT henuz gelmediyse WFD varsayilan video PID'ine (0x1011) kilitlen */
	if (!c->vid_var && pid == KK_WFD_VIDEO_PID && pusi && plen >= 9u &&
	    pay[0] == 0x00u && pay[1] == 0x00u && pay[2] == 0x01u && (pay[3] & 0xf0u) == 0xe0u) {
		c->vid_pid = pid;
		c->vid_var = 1;
	}
	if (!c->vid_var || pid != c->vid_pid)
		return;

	if (pusi) {
		size_t phdr;

		kk_ts_au_bosalt(c);
		if (plen < 9u || pay[0] != 0x00u || pay[1] != 0x00u || pay[2] != 0x01u || (pay[3] & 0xf0u) != 0xe0u)
			return;
		phdr = 9u + (size_t)pay[8];
		if (phdr > plen)
			return;
		pay += phdr;
		plen -= phdr;
		c->au_aktif = 1;
		c->au_tasti = 0;
		c->au_n = 0;
	}
	if (!c->au_aktif || c->au_tasti || plen == 0u)
		return;
	if (c->au_n + plen > KK_TS_AU_AZAMI) {
		c->au_tasti = 1;
		return;
	}
	memcpy(c->au + c->au_n, pay, plen);
	c->au_n += plen;
}

static inline void kk_ts_ham_besle(struct kk_ts_coz *c, const uint8_t *buf, size_t len)
{
	size_t off = 0;

	while (off + KK_TS_PKT_BOY <= len) {
		if (buf[off] != 0x47u) {
			off++;
			continue;
		}
		kk_ts_paket_isle(c, buf + off);
		off += KK_TS_PKT_BOY;
	}
}

static inline void kk_ts_rtp_besle(struct kk_ts_coz *c, const uint8_t *buf, size_t len)
{
	size_t off, plen;
	uint16_t seq;

	c->rtp_pkt++;
	c->rtp_bayt += len;

	/* Ham MPEG-TS UDP gelirse (0x47 ile baslar, boy 188 kati) dogrudan isle */
	if (len >= KK_TS_PKT_BOY && (len % KK_TS_PKT_BOY) == 0 && buf[0] == 0x47u &&
	    (len < 2u * KK_TS_PKT_BOY || buf[KK_TS_PKT_BOY] == 0x47u)) {
		kk_ts_ham_besle(c, buf, len);
		return;
	}

	if (len < 12u || (buf[0] >> 6) != 2u) {
		c->rtp_hata++;
		return;
	}
	seq = (uint16_t)(((uint16_t)buf[2] << 8) | buf[3]);
	if (c->rtp_seq_var) {
		uint16_t diff = (uint16_t)(seq - c->rtp_son_seq);
		if (diff > 1u && diff < 1000u)
			c->rtp_kayip += (unsigned long)(diff - 1u);
	}
	c->rtp_son_seq = seq;
	c->rtp_seq_var = 1;

	off = 12u + (size_t)(buf[0] & 0x0fu) * 4u;
	if (off > len) {
		c->rtp_hata++;
		return;
	}
	if (buf[0] & 0x10u) { /* RTP extension */
		size_t elen;
		if (off + 4u > len) {
			c->rtp_hata++;
			return;
		}
		elen = (size_t)(((uint16_t)buf[off + 2] << 8) | buf[off + 3]) * 4u;
		off += 4u + elen;
		if (off > len) {
			c->rtp_hata++;
			return;
		}
	}
	plen = len - off;
	if (buf[0] & 0x20u) { /* padding */
		uint8_t pad;
		if (plen == 0u) {
			c->rtp_hata++;
			return;
		}
		pad = buf[len - 1u];
		if (pad > plen) {
			c->rtp_hata++;
			return;
		}
		plen -= pad;
	}
	kk_ts_ham_besle(c, buf + off, plen);
}

static inline void kk_ts_bitir(struct kk_ts_coz *c)
{
	kk_ts_au_bosalt(c);
}

/* G150 B2: Oturum ici bicim degisiminde sayaclari koruyarak yarim AU/PID durumunu sifirla */
static inline void kk_ts_yeniden_kur(struct kk_ts_coz *c)
{
	if (!c)
		return;
	c->au_n = 0;
	c->au_aktif = 0;
	c->au_tasti = 0;
	c->pmt_var = 0;
	c->vid_var = 0;
}

#endif /* KK_MPEGTS_H */
