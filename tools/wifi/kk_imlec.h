/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G150 (MS-MICE E3, B3): [MS-WDHCE] Donanim Imleci (microsoft_cursor)
 * - UDP+RTP (V=2) uzerinden gelen MS-WDHCE paketlerini (network byte order / big-endian)
 *   ayristirir:
 *     * MsgType 0x01: Konum guncelleme (7 B: type, size, XPos i16, YPos i16)
 *     * MsgType 0x02: Sekil baslangici (18 B baslik + PNG verisi; CursorImageType 1/2/3)
 *     * MsgType 0x03: Sekil devami (13 B baslik + ofsetli PNG parcasi)
 * - dlopen("libz.so.1") uzerinden uncompress + saf-C PNG (IHDR/PLTE/tRNS/IDAT,
 *   renk tipleri 0/2/3/4/6, 8-bit, 5 PNG filtresi) -> 128x128 ARGB8888 bitmap.
 * - Derleme zamani ek kutuphane yok (-ldl); GLIBC <= 2.34 guvenli.
 * - Kural 22: hicbir adres/kimlik gunluge basilmaz; yalniz sayac/olcum tutulur.
 */
#ifndef KK_IMLEC_H
#define KK_IMLEC_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define KK_IMLEC_MAX_W		128u
#define KK_IMLEC_MAX_H		128u
#define KK_IMLEC_MAX_PNG	(256u * 1024u)

struct kk_imlec_goruntu {
	int gorunur;		/* 1 = aktif bitmap cizilebilir */
	int16_t x;		/* video uzayinda ust-sol X (isaretli) */
	int16_t y;		/* video uzayinda ust-sol Y (isaretli) */
	uint16_t hot_x;
	uint16_t hot_y;
	uint16_t w;
	uint16_t h;
	uint8_t tip;		/* 1=kapali, 2=maskeli PNG, 3=renkli ARGB PNG */
	uint32_t piksel[KK_IMLEC_MAX_W * KK_IMLEC_MAX_H]; /* 0xAARRGGBB */
	unsigned long surum;	/* her degisimde artar */
};

struct kk_imlec_durum {
	int etkin;		/* --imlec CLI bayragi */
	unsigned port;		/* UDP dinleme portu (varsayilan 19002) */
	int fd;

	/* dlopen libz */
	void *h_z;
	int (*z_uncompress)(uint8_t *dst, unsigned long *dst_len,
			    const uint8_t *src, unsigned long src_len);

	/* Parcali PNG birlestirme */
	int parca_aktif;
	uint16_t parca_id;
	uint32_t parca_toplam;
	uint32_t parca_alinan;
	uint8_t parca_tip;
	int16_t parca_x;
	int16_t parca_y;
	uint16_t parca_hx;
	uint16_t parca_hy;
	uint8_t *png_buf;	/* KK_IMLEC_MAX_PNG */
	uint8_t *parca_mask;	/* her 1 B icin alindi bayragi (out-of-order guvenli) */

	/* Aktif goruntu */
	struct kk_imlec_goruntu gor;

	/* Sayaclar */
	unsigned long rx_pkt;
	unsigned long rx_konum;
	unsigned long rx_sekil;
	unsigned long rx_devam;
	unsigned long rx_gizle;
	unsigned long png_ok;
	unsigned long png_hata;
	unsigned long rx_hata;
	long long son_rx_us;
};

static inline uint16_t kk_im_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static inline uint32_t kk_im_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint8_t kk_png_paeth(uint8_t a, uint8_t b, uint8_t c)
{
	int p = (int)a + (int)b - (int)c;
	int pa = p - (int)a; if (pa < 0) pa = -pa;
	int pb = p - (int)b; if (pb < 0) pb = -pb;
	int pc = p - (int)c; if (pc < 0) pc = -pc;
	if (pa <= pb && pa <= pc) return a;
	if (pb <= pc) return b;
	return c;
}

static inline int kk_imlec_ac(struct kk_imlec_durum *im)
{
	static const char *const zad[] = { "libz.so.1", "libz.so", NULL };

	if (!im)
		return -1;
	im->fd = -1;
	im->png_buf = (uint8_t *)malloc(KK_IMLEC_MAX_PNG);
	im->parca_mask = (uint8_t *)malloc(KK_IMLEC_MAX_PNG);
	if (!im->png_buf || !im->parca_mask)
		return -1;
	for (int i = 0; zad[i]; i++) {
		im->h_z = dlopen(zad[i], RTLD_NOW | RTLD_LOCAL);
		if (im->h_z) {
			*(void **)&im->z_uncompress = dlsym(im->h_z, "uncompress");
			if (im->z_uncompress)
				return 0;
			dlclose(im->h_z);
			im->h_z = NULL;
		}
	}
	return -1;
}

static inline void kk_imlec_kapat(struct kk_imlec_durum *im)
{
	if (!im)
		return;
	if (im->fd >= 0) {
		close(im->fd);
		im->fd = -1;
	}
	free(im->png_buf);
	free(im->parca_mask);
	im->png_buf = NULL;
	im->parca_mask = NULL;
	if (im->h_z) {
		dlclose(im->h_z);
		im->h_z = NULL;
		im->z_uncompress = NULL;
	}
	im->parca_aktif = 0;
	im->gor.gorunur = 0;
}

static inline void kk_imlec_sifirla(struct kk_imlec_durum *im)
{
	if (!im)
		return;
	im->parca_aktif = 0;
	im->gor.gorunur = 0;
	im->gor.w = 0;
	im->gor.h = 0;
	im->gor.surum++;
}

/* Standart 8-bit non-interlaced PNG -> 0xAARRGGBB (<= 128x128) */
static inline int kk_imlec_png_coz(struct kk_imlec_durum *im, const uint8_t *png, size_t len,
				   uint16_t *out_w, uint16_t *out_h, uint32_t *out_px)
{
	static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
	size_t off = 8u;
	uint32_t w = 0, h = 0;
	uint8_t bitd = 0, ctype = 0, comp = 0, filt = 0, inter = 0;
	int ihdr_ok = 0;
	uint8_t plte[256 * 3];
	unsigned plte_n = 0;
	uint8_t trns[256];
	unsigned trns_n = 0;
	uint8_t *idat = NULL;
	size_t idat_n = 0, idat_kap = 0;
	uint8_t *raw = NULL;
	int rc = -1;

	if (!im || !im->z_uncompress || !png || len < 33u || memcmp(png, sig, 8) != 0)
		return -1;
	memset(trns, 0xff, sizeof(trns));

	while (off + 12u <= len) {
		uint32_t clen = kk_im_be32(png + off);
		const uint8_t *tag = png + off + 4u;
		const uint8_t *dat = png + off + 8u;
		if ((size_t)clen > len - off - 12u)
			break;
		if (memcmp(tag, "IHDR", 4) == 0 && clen >= 13u) {
			w = kk_im_be32(dat);
			h = kk_im_be32(dat + 4u);
			bitd = dat[8];
			ctype = dat[9];
			comp = dat[10];
			filt = dat[11];
			inter = dat[12];
			ihdr_ok = 1;
		} else if (memcmp(tag, "PLTE", 4) == 0 && (clen % 3u) == 0u) {
			unsigned n = clen / 3u;
			if (n > 256u) n = 256u;
			memcpy(plte, dat, (size_t)n * 3u);
			plte_n = n;
		} else if (memcmp(tag, "tRNS", 4) == 0) {
			unsigned n = clen > 256u ? 256u : clen;
			memcpy(trns, dat, n);
			trns_n = n;
		} else if (memcmp(tag, "IDAT", 4) == 0 && clen > 0u) {
			if (idat_n + clen > KK_IMLEC_MAX_PNG)
				goto cik;
			if (idat_n + clen > idat_kap) {
				size_t yk = idat_kap ? idat_kap * 2u : 4096u;
				while (yk < idat_n + clen) yk *= 2u;
				uint8_t *np = (uint8_t *)realloc(idat, yk);
				if (!np)
					goto cik;
				idat = np;
				idat_kap = yk;
			}
			memcpy(idat + idat_n, dat, clen);
			idat_n += clen;
		} else if (memcmp(tag, "IEND", 4) == 0) {
			break;
		}
		off += 12u + (size_t)clen;
	}

	if (!ihdr_ok || w == 0 || h == 0 || w > KK_IMLEC_MAX_W || h > KK_IMLEC_MAX_H ||
	    bitd != 8u || comp != 0u || filt != 0u || inter != 0u || !idat || idat_n == 0)
		goto cik;

	unsigned bpp = 0;
	if (ctype == 6u) bpp = 4u;      /* RGBA */
	else if (ctype == 2u) bpp = 3u; /* RGB */
	else if (ctype == 4u) bpp = 2u; /* GrayA */
	else if (ctype == 0u || ctype == 3u) bpp = 1u; /* Gray / Indexed */
	else goto cik;

	size_t stride = (size_t)w * bpp;
	unsigned long raw_sz = (unsigned long)(h * (1u + stride));
	raw = (uint8_t *)malloc(raw_sz);
	if (!raw)
		goto cik;
	if (im->z_uncompress(raw, &raw_sz, idat, (unsigned long)idat_n) != 0 ||
	    raw_sz < (unsigned long)(h * (1u + stride)))
		goto cik;

	/* PNG satir filtrelerini yerinde geri coz */
	for (uint32_t y = 0; y < h; y++) {
		uint8_t *row = raw + (size_t)y * (1u + stride);
		uint8_t ft = row[0];
		uint8_t *cur = row + 1u;
		uint8_t *prv = (y > 0) ? (raw + (size_t)(y - 1u) * (1u + stride) + 1u) : NULL;

		if (ft == 0u) {
			/* None */
		} else if (ft == 1u) {
			for (size_t i = bpp; i < stride; i++)
				cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
		} else if (ft == 2u) {
			if (prv) {
				for (size_t i = 0; i < stride; i++)
					cur[i] = (uint8_t)(cur[i] + prv[i]);
			}
		} else if (ft == 3u) {
			for (size_t i = 0; i < stride; i++) {
				uint8_t a = (i >= bpp) ? cur[i - bpp] : 0u;
				uint8_t b = prv ? prv[i] : 0u;
				cur[i] = (uint8_t)(cur[i] + (uint8_t)(((unsigned)a + (unsigned)b) >> 1));
			}
		} else if (ft == 4u) {
			for (size_t i = 0; i < stride; i++) {
				uint8_t a = (i >= bpp) ? cur[i - bpp] : 0u;
				uint8_t b = prv ? prv[i] : 0u;
				uint8_t c = (prv && i >= bpp) ? prv[i - bpp] : 0u;
				cur[i] = (uint8_t)(cur[i] + kk_png_paeth(a, b, c));
			}
		} else {
			goto cik;
		}
	}

	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *cur = raw + (size_t)y * (1u + stride) + 1u;
		uint32_t *dst = out_px + (size_t)y * w;
		for (uint32_t x = 0; x < w; x++) {
			uint8_t r = 0, g = 0, b = 0, a = 255u;
			if (ctype == 6u) {
				r = cur[x * 4u]; g = cur[x * 4u + 1u];
				b = cur[x * 4u + 2u]; a = cur[x * 4u + 3u];
			} else if (ctype == 2u) {
				r = cur[x * 3u]; g = cur[x * 3u + 1u]; b = cur[x * 3u + 2u];
			} else if (ctype == 4u) {
				r = g = b = cur[x * 2u]; a = cur[x * 2u + 1u];
			} else if (ctype == 0u) {
				r = g = b = cur[x];
			} else if (ctype == 3u) {
				unsigned idx = cur[x];
				if (idx < plte_n) {
					r = plte[idx * 3u];
					g = plte[idx * 3u + 1u];
					b = plte[idx * 3u + 2u];
				}
				if (idx < trns_n)
					a = trns[idx];
			}
			dst[x] = ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
		}
	}

	*out_w = (uint16_t)w;
	*out_h = (uint16_t)h;
	rc = 0;

cik:
	free(raw);
	free(idat);
	return rc;
}

static inline int kk_imlec_parca_ekle(struct kk_imlec_durum *im, uint32_t off,
				      const uint8_t *dat, uint32_t n)
{
	if (!im->parca_aktif || !im->png_buf || !im->parca_mask)
		return 0;
	if (off >= im->parca_toplam || n > im->parca_toplam - off) {
		im->rx_hata++;
		return 0;
	}
	memcpy(im->png_buf + off, dat, n);
	for (uint32_t i = 0; i < n; i++) {
		if (!im->parca_mask[off + i]) {
			im->parca_mask[off + i] = 1u;
			im->parca_alinan++;
		}
	}
	if (im->parca_alinan < im->parca_toplam)
		return 0;

	im->parca_aktif = 0;
	uint16_t w = 0, h = 0;
	if (kk_imlec_png_coz(im, im->png_buf, im->parca_toplam, &w, &h, im->gor.piksel) == 0) {
		im->gor.w = w;
		im->gor.h = h;
		im->gor.x = im->parca_x;
		im->gor.y = im->parca_y;
		im->gor.hot_x = im->parca_hx;
		im->gor.hot_y = im->parca_hy;
		im->gor.tip = im->parca_tip;
		im->gor.gorunur = 1;
		im->gor.surum++;
		im->png_ok++;
		return 1;
	}
	im->png_hata++;
	return 0;
}

/* Gelen UDP paketini isle. Ekranda yeniden cizim gerekiyorsa 1, aksi halde 0 doner. */
static inline int kk_imlec_udp_isle(struct kk_imlec_durum *im, const uint8_t *buf, size_t len,
				    long long simdi_us)
{
	const uint8_t *p = buf;
	size_t n = len;

	if (!im || !buf || len < 7u)
		return 0;
	im->rx_pkt++;
	im->son_rx_us = simdi_us;

	/* Standart RFC 3550 12 B RTP basligini soy (V=2) */
	if (len >= 12u && (buf[0] >> 6) == 2u) {
		size_t off = 12u + (size_t)(buf[0] & 0x0fu) * 4u;
		if (off > len) { im->rx_hata++; return 0; }
		if (buf[0] & 0x10u) {
			if (off + 4u > len) { im->rx_hata++; return 0; }
			size_t elen = (size_t)kk_im_be16(buf + off + 2u) * 4u;
			off += 4u + elen;
			if (off > len) { im->rx_hata++; return 0; }
		}
		size_t plen = len - off;
		if (buf[0] & 0x20u) {
			if (plen == 0u || buf[len - 1u] > plen) { im->rx_hata++; return 0; }
			plen -= buf[len - 1u];
		}
		p = buf + off;
		n = plen;
	}
	if (n < 7u) {
		im->rx_hata++;
		return 0;
	}

	uint8_t tip = p[0];
	uint16_t psz = kk_im_be16(p + 1u);
	if (psz > n || psz < 7u) {
		im->rx_hata++;
		return 0;
	}

	if (tip == 0x01u) {
		/* Konum guncelleme: [0]=1, [1..2]=size(7), [3..4]=XPos, [5..6]=YPos */
		int16_t nx = (int16_t)kk_im_be16(p + 3u);
		int16_t ny = (int16_t)kk_im_be16(p + 5u);
		im->rx_konum++;
		im->gor.x = nx;
		im->gor.y = ny;
		im->gor.surum++;
		return im->gor.gorunur ? 1 : 0;
	}

	if (tip == 0x02u) {
		/* Sekil baslangici: 18 B baslik + ilk PNG parcasi */
		if (psz < 18u) { im->rx_hata++; return 0; }
		uint32_t tot_sz = kk_im_be32(p + 3u);
		uint16_t cid = kk_im_be16(p + 7u);
		int16_t nx = (int16_t)kk_im_be16(p + 9u);
		int16_t ny = (int16_t)kk_im_be16(p + 11u);
		uint8_t itype = p[13];
		uint16_t hx = kk_im_be16(p + 14u);
		uint16_t hy = kk_im_be16(p + 16u);
		im->rx_sekil++;

		if (itype == 0x01u || tot_sz == 0u) {
			/* Disabled: imleci gizle */
			im->parca_aktif = 0;
			im->rx_gizle++;
			int deg = im->gor.gorunur ? 1 : 0;
			im->gor.gorunur = 0;
			im->gor.surum++;
			return deg;
		}
		if ((itype != 0x02u && itype != 0x03u) || tot_sz > KK_IMLEC_MAX_PNG) {
			im->rx_hata++;
			return 0;
		}
		im->parca_aktif = 1;
		im->parca_id = cid;
		im->parca_toplam = tot_sz;
		im->parca_alinan = 0;
		im->parca_tip = itype;
		im->parca_x = nx;
		im->parca_y = ny;
		im->parca_hx = hx;
		im->parca_hy = hy;
		memset(im->parca_mask, 0, tot_sz);
		uint32_t clen = (uint32_t)(psz - 18u);
		return kk_imlec_parca_ekle(im, 0u, p + 18u, clen);
	}

	if (tip == 0x03u) {
		/* Sekil devami: 13 B baslik + ofsetli PNG parcasi */
		if (psz < 13u) { im->rx_hata++; return 0; }
		uint32_t tot_sz = kk_im_be32(p + 3u);
		uint16_t cid = kk_im_be16(p + 7u);
		uint32_t poff = kk_im_be32(p + 9u);
		im->rx_devam++;
		if (!im->parca_aktif || cid != im->parca_id || tot_sz != im->parca_toplam) {
			im->rx_hata++;
			return 0;
		}
		uint32_t clen = (uint32_t)(psz - 13u);
		return kk_imlec_parca_ekle(im, poff, p + 13u, clen);
	}

	im->rx_hata++;
	return 0;
}

#endif /* KK_IMLEC_H */
