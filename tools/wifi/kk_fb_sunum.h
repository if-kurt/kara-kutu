/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G150 (MS-MICE E3): DRM uc tamponlu vsync sayfa cevirme (/dev/dri/card0)
 * + /dev/fb0 (FBIO_WAITFORVSYNC) yedekli, 4 is parcacikli hizli YUV420 -> XRGB8888 sunucu
 * + G150 B3 donanim imleci (MS-WDHCE) cached golge tamponu ve 60 Hz imlec-yalniz flip.
 * - /dev/fb0 veya DRM WC bellekten ASLA geri okuma yapilmaz.
 * - Imlec kapaliyken golge tamponu ayrilmaz (0 ek maliyet).
 */
#ifndef KK_FB_SUNUM_H
#define KK_FB_SUNUM_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include "kk_h264_dec.h"
#include "kk_imlec.h"

#define KK_FB_MAX_DIM	4096u
#define KK_FB_BANT_SAY	4

enum kk_olcek_kip {
	KK_OLCEK_SIGDIR = 0,	/* orani koru, siyah kenar (varsayilan) */
	KK_OLCEK_DOLDUR = 1,	/* orani koru, tasan ust-alt/yan kirpilir (bozulmasiz tam ekran) */
	KK_OLCEK_UZAT   = 2,	/* tum ekrana esnet */
	KK_OLCEK_PANEL  = 3,	/* G156-E: 2312x1080 sanal ekran -> ust-alt siyah serit varsa kirp+olcekle, yoksa yatayda ac */
};

/* G156-E: Panel kipi otomatik ust-alt siyah serit (letterbox) vs anamorfik sikistirma algilayici */
struct kk_panel_algi {
	int kurulu;
	int serit;		/* 1=ust-alt siyah serit kirpiliyor, 0=sikistirilmis (tam kare yatayda ac) */
	uint32_t aktif_y0;
	uint32_t aktif_ch;
	uint32_t aday_y0;
	uint32_t aday_ch;
	int aday_say;
	unsigned kare_say;
	int son_w, son_h;
};

static inline int kk_panel_satir_siyah(const uint8_t *satir, int w)
{
	int adim = w / 32;
	unsigned top = 0, n = 0;

	if (adim < 1) adim = 1;
	for (int x = adim / 2; x < w; x += adim) {
		uint8_t y = satir[x];
		if (y > 24u)
			return 0;
		top += y;
		n++;
	}
	return (n > 0 && (top / n) <= 20u) ? 1 : 0;
}

/* 1 donerse src_y0/src_ch degisti (geometri yeniden kurulmali) */
static inline int kk_panel_serit_tara(struct kk_panel_algi *pa, const struct kk_yuv_kare *k)
{
	if (!pa || !k || !k->y || k->w <= 0 || k->h <= 0)
		return 0;
	if (k->w != pa->son_w || k->h != pa->son_h) {
		memset(pa, 0, sizeof(*pa));
		pa->son_w = k->w;
		pa->son_h = k->h;
		pa->aktif_y0 = 0u;
		pa->aktif_ch = (uint32_t)k->h;
	}
	pa->kare_say++;
	if (pa->kurulu && (pa->kare_say % 15u) != 0u)
		return 0;

	int maks_b = k->h / 4;
	int min_b = k->h / 20;	/* 1080p'de >= 54 px (2312x1080 letterbox ~91 px) */
	uint32_t top = 0, bot = 0;

	for (int y = 0; y < maks_b; y++) {
		if (kk_panel_satir_siyah(k->y + (size_t)y * (size_t)k->sy, k->w))
			top = (uint32_t)(y + 1);
		else
			break;
	}
	for (int y = 0; y < maks_b; y++) {
		int ry = k->h - 1 - y;
		if (kk_panel_satir_siyah(k->y + (size_t)ry * (size_t)k->sy, k->w))
			bot = (uint32_t)(y + 1);
		else
			break;
	}

	uint32_t ny0 = 0u, nch = (uint32_t)k->h;
	int nserit = 0;
	int fark = (top > bot) ? (int)(top - bot) : (int)(bot - top);
	if ((int)top >= min_b && (int)bot >= min_b && fark <= 16 && (top + bot) <= (uint32_t)(k->h / 2)) {
		/* Simetrik ortalama ile titremsiz kirpma */
		uint32_t b = (top + bot) / 2u;
		b &= ~1u;	/* 4:2:0 chroma hizalamasi */
		ny0 = b;
		nch = (uint32_t)k->h - 2u * b;
		nserit = 1;
	}

	if (!pa->kurulu) {
		pa->kurulu = 1;
		pa->serit = nserit;
		pa->aktif_y0 = ny0;
		pa->aktif_ch = nch;
		pa->aday_say = 0;
		printf("E3_PANEL_ALGI tip=%s top=%u bot=%u src=%dx%u@0,%u\n",
		       nserit ? "serit" : "sikistirma", top, bot, k->w, nch, ny0);
		fflush(stdout);
		return 1;
	}

	int dy = (ny0 > pa->aktif_y0) ? (int)(ny0 - pa->aktif_y0) : (int)(pa->aktif_y0 - ny0);
	int dh = (nch > pa->aktif_ch) ? (int)(nch - pa->aktif_ch) : (int)(pa->aktif_ch - nch);
	if (nserit == pa->serit && dy <= 4 && dh <= 8) {
		pa->aday_say = 0;
		return 0;
	}
	int ady = (ny0 > pa->aday_y0) ? (int)(ny0 - pa->aday_y0) : (int)(pa->aday_y0 - ny0);
	if (pa->aday_say > 0 && ady <= 4) {
		pa->aday_say++;
	} else {
		pa->aday_y0 = ny0;
		pa->aday_ch = nch;
		pa->aday_say = 1;
	}
	if (pa->aday_say >= 3) {
		pa->serit = nserit;
		pa->aktif_y0 = ny0;
		pa->aktif_ch = nch;
		pa->aday_say = 0;
		printf("E3_PANEL_ALGI tip=%s top=%u bot=%u src=%dx%u@0,%u\n",
		       nserit ? "serit" : "sikistirma", top, bot, k->w, nch, ny0);
		fflush(stdout);
		return 1;
	}
	return 0;
}

struct kk_fb_sunum;

struct kk_fb_isci_arg {
	struct kk_fb_sunum *f;
	int id;
};

struct kk_drm_buf {
	uint32_t handle;
	uint32_t fb_id;
	uint32_t pitch;
	uint64_t size;
	uint8_t *map;
};

struct kk_imlec_kutu {
	int gecerli;
	uint32_t x0, y0, x1, y1; /* ekran (0..w, 0..h) koordinatlarinda */
};

struct kk_fb_sunum {
	/* Ortak geometri + hedef tampon */
	int fd;		/* fbdev fd (yedek / sim) */
	uint8_t *fb_map;/* fbdev mmap tabani */
	uint8_t *p;	/* aktif YUV->RGB yazim hedefi (DRM/fb veya golge) */
	size_t boy;
	uint32_t satir;
	uint32_t fb_satir;
	uint32_t w, h, xoff, yoff;
	int yatay;	/* 1 = 90° CW dondur (varsayilan), 0 = donussuz */
	enum kk_olcek_kip olcek;
	int vsync_etkin;

	/* G149: DRM uc tamponlu (triple-buffer, yedek cift) vsync sayfa cevirme */
	int drm_fd;
	int drm_aktif;
	int drm_nbuf;
	uint32_t crtc_id;
	uint32_t orig_fb_id;
	struct kk_drm_buf dbuf[3];
	int front_idx;		/* -1 = henuz orig_fb, 0..drm_nbuf-1 = ekranda / son gonderilen */
	int next_idx;		/* siradaki bos cizim tamponu */
	int flip_bekliyor;
	unsigned long long flip_say;
	unsigned long long flip_bekle_us;

	/* G150 B3: Cached DRAM golge tamponu (yalniz imlec_golge=1 iken ayrilir) */
	int imlec_golge;
	uint8_t *arka_rgb;
	uint32_t arka_satir;
	unsigned long vid_nesil;
	unsigned long dbuf_nesil[3];
	struct kk_imlec_kutu dbuf_kutu[3];

	/* On-hesapli BT.709 YUV->RGB tablolari */
	int32_t lut_y[256];
	int32_t lut_rv[256];
	int32_t lut_gu[256];
	int32_t lut_gv[256];
	int32_t lut_bu[256];
	uint8_t clip[1024];

	/* On-hesapli olcek/donus esleme tablolari */
	int son_sw, son_sh;
	int son_yatay;
	enum kk_olcek_kip son_olcek;
	uint32_t src_x0, src_y0, src_cw, src_ch;
	struct kk_panel_algi panel;
	uint32_t out_w, out_h, ox, oy;
	uint16_t map_x[KK_FB_MAX_DIM];
	uint16_t map_y[KK_FB_MAX_DIM];
	int siyah_temiz;

	/* Kalici is parcacigi havuzu (3 isci + ana is parcacigi = 4 bant) */
	pthread_mutex_t mtx;
	pthread_cond_t cv_bas;
	pthread_cond_t cv_bit;
	pthread_t isci[KK_FB_BANT_SAY - 1];
	struct kk_fb_isci_arg iarg[KK_FB_BANT_SAY - 1];
	int havuz_acik;
	int dur;
	unsigned long is_no;
	int biten;
	const struct kk_yuv_kare *aktif_k;
};

static inline void kk_fb_lut_kur(struct kk_fb_sunum *f)
{
	int i;

	for (i = 0; i < 256; i++) {
		int c = i - 16;
		int d = i - 128;
		f->lut_y[i]  =  298 * c + 128;
		f->lut_rv[i] =  459 * d; /* BT.709: 1.7927 * 256 */
		f->lut_gu[i] =  -55 * d; /* BT.709: -0.2132 * 256 */
		f->lut_gv[i] = -136 * d; /* BT.709: -0.5329 * 256 */
		f->lut_bu[i] =  541 * d; /* BT.709: 2.1124 * 256 */
	}
	for (i = 0; i < 1024; i++) {
		int v = i - 384;
		if (v < 0) v = 0;
		else if (v > 255) v = 255;
		f->clip[i] = (uint8_t)v;
	}
}

/* G149 A4: Tum tamponu saf opak siyahla (0xff000000: A=255, R=G=B=0) doldur */
static inline void kk_fb_tampon_siyahla(uint8_t *base, uint32_t satir, uint32_t w, uint32_t h)
{
	uint32_t row[KK_FB_MAX_DIM];
	size_t sb = (size_t)w * 4u;

	if (!base || !w || !h || w > KK_FB_MAX_DIM)
		return;
	for (uint32_t x = 0; x < w; x++)
		row[x] = 0xff000000u;
	for (uint32_t y = 0; y < h; y++)
		memcpy(base + (size_t)y * satir, row, sb);
}

static inline void kk_fb_siyah(struct kk_fb_sunum *f)
{
	if (!f)
		return;
	if (f->arka_rgb)
		kk_fb_tampon_siyahla(f->arka_rgb, f->arka_satir, f->w, f->h);
	if (f->drm_aktif) {
		for (int i = 0; i < f->drm_nbuf; i++) {
			if (f->dbuf[i].map)
				kk_fb_tampon_siyahla(f->dbuf[i].map, f->dbuf[i].pitch, f->w, f->h);
			f->dbuf_nesil[i] = 0;
			f->dbuf_kutu[i].gecerli = 0;
		}
	} else if (f->fb_map) {
		kk_fb_tampon_siyahla(f->fb_map + (size_t)f->yoff * f->fb_satir + (size_t)f->xoff * 4u,
				     f->fb_satir, f->w, f->h);
		f->dbuf_nesil[0] = 0;
		f->dbuf_kutu[0].gecerli = 0;
	}
}

static inline void kk_drm_flip_bekle(struct kk_fb_sunum *f)
{
	if (!f || !f->drm_aktif || !f->flip_bekliyor)
		return;
	struct pollfd pfd = { .fd = f->drm_fd, .events = POLLIN };
	char buf[256];
	int pr = poll(&pfd, 1, 100);
	if (pr > 0 && (pfd.revents & POLLIN)) {
		ssize_t n = read(f->drm_fd, buf, sizeof(buf));
		(void)n;
	}
	f->flip_bekliyor = 0;
}

static inline void kk_drm_orig_geri(struct kk_fb_sunum *f)
{
	if (!f || !f->drm_aktif || f->front_idx < 0 || !f->orig_fb_id)
		return;
	kk_drm_flip_bekle(f);
	struct drm_mode_crtc_page_flip pf;
	memset(&pf, 0, sizeof(pf));
	pf.crtc_id = f->crtc_id;
	pf.fb_id = f->orig_fb_id;
	pf.flags = DRM_MODE_PAGE_FLIP_EVENT;
	if (ioctl(f->drm_fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf) == 0) {
		f->flip_bekliyor = 1;
		kk_drm_flip_bekle(f);
	}
	f->front_idx = -1;
}

static inline void kk_drm_kapat_ic(struct kk_fb_sunum *f)
{
	if (!f || f->drm_fd < 0)
		return;
	kk_drm_orig_geri(f);
	for (int i = 0; i < 3; i++) {
		if (f->dbuf[i].map && f->dbuf[i].size) {
			munmap(f->dbuf[i].map, (size_t)f->dbuf[i].size);
			f->dbuf[i].map = NULL;
		}
		if (f->dbuf[i].fb_id) {
			ioctl(f->drm_fd, DRM_IOCTL_MODE_RMFB, &f->dbuf[i].fb_id);
			f->dbuf[i].fb_id = 0;
		}
		if (f->dbuf[i].handle) {
			struct drm_mode_destroy_dumb dd;
			memset(&dd, 0, sizeof(dd));
			dd.handle = f->dbuf[i].handle;
			ioctl(f->drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
			f->dbuf[i].handle = 0;
		}
	}
	close(f->drm_fd);
	f->drm_fd = -1;
	f->drm_aktif = 0;
	f->drm_nbuf = 0;
	f->p = NULL;
}

static inline int kk_drm_ac_ic(struct kk_fb_sunum *f)
{
	const char *dyol = getenv("KK_DRM");
	if (!dyol || !dyol[0])
		dyol = "/dev/dri/card0";
	int fd = open(dyol, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return -1;

	struct drm_mode_card_res res;
	uint32_t fbs[8], crtcs[8], conns[8], encs[8];
	memset(&res, 0, sizeof(res));
	res.fb_id_ptr = (uint64_t)(uintptr_t)fbs; res.count_fbs = 8;
	res.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs; res.count_crtcs = 8;
	res.connector_id_ptr = (uint64_t)(uintptr_t)conns; res.count_connectors = 8;
	res.encoder_id_ptr = (uint64_t)(uintptr_t)encs; res.count_encoders = 8;
	if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0 || res.count_crtcs == 0) {
		close(fd);
		return -1;
	}
	struct drm_mode_crtc crtc;
	memset(&crtc, 0, sizeof(crtc));
	crtc.crtc_id = crtcs[0];
	if (ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &crtc) < 0 || !crtc.fb_id ||
	    !crtc.mode.hdisplay || !crtc.mode.vdisplay ||
	    crtc.mode.hdisplay > KK_FB_MAX_DIM || crtc.mode.vdisplay > KK_FB_MAX_DIM) {
		close(fd);
		return -1;
	}

	f->drm_fd = fd;
	f->crtc_id = crtc.crtc_id;
	f->orig_fb_id = crtc.fb_id;
	f->w = crtc.mode.hdisplay;
	f->h = crtc.mode.vdisplay;
	f->xoff = 0;
	f->yoff = 0;
	f->front_idx = -1;
	f->next_idx = 0;
	f->flip_bekliyor = 0;
	f->drm_nbuf = 0;

	/* 3 dumb tampon dene (60 fps yirtilmasiz uc tampon), bellek yetmezse 2 ile devam */
	for (int i = 0; i < 3; i++) {
		struct drm_mode_create_dumb cd;
		struct drm_mode_fb_cmd2 fb2;
		struct drm_mode_map_dumb md;

		memset(&cd, 0, sizeof(cd));
		cd.width = f->w;
		cd.height = f->h;
		cd.bpp = 32;
		if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) < 0) {
			if (i >= 2) break;
			goto hata;
		}
		f->dbuf[i].handle = cd.handle;
		f->dbuf[i].pitch = cd.pitch;
		f->dbuf[i].size = cd.size;

		memset(&fb2, 0, sizeof(fb2));
		fb2.width = f->w;
		fb2.height = f->h;
		fb2.pixel_format = 0x34325258u; /* XR24 = DRM_FORMAT_XRGB8888 */
		fb2.handles[0] = cd.handle;
		fb2.pitches[0] = cd.pitch;
		if (ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb2) < 0) {
			if (i >= 2) {
				struct drm_mode_destroy_dumb dd = { .handle = cd.handle };
				ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
				f->dbuf[i].handle = 0;
				break;
			}
			goto hata;
		}
		f->dbuf[i].fb_id = fb2.fb_id;

		memset(&md, 0, sizeof(md));
		md.handle = cd.handle;
		if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md) < 0)
			goto hata;
		void *m = mmap(NULL, (size_t)cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)md.offset);
		if (m == MAP_FAILED)
			goto hata;
		f->dbuf[i].map = (uint8_t *)m;
		kk_fb_tampon_siyahla(f->dbuf[i].map, f->dbuf[i].pitch, f->w, f->h);
		f->drm_nbuf = i + 1;
	}
	if (f->drm_nbuf < 2)
		goto hata;

	f->satir = f->dbuf[0].pitch;
	f->boy = (size_t)f->dbuf[0].size;
	f->p = f->dbuf[0].map;
	f->drm_aktif = 1;
	return 0;

hata:
	kk_drm_kapat_ic(f);
	return -1;
}

static inline void kk_fb_bant_yatay(const struct kk_fb_sunum *f, const struct kk_yuv_kare *k,
				    uint32_t dy0, uint32_t dy1)
{
	const uint8_t *clip = f->clip + 384;
	uint32_t col[4][KK_FB_MAX_DIM];
	uint32_t row_buf[KK_FB_MAX_DIM];
	uint32_t dy = dy0;
	int sh = k->h;
	uint32_t out_w = f->out_w;
	size_t satir_bayt = (size_t)out_w * 4u;
	uint32_t xbase = f->ox + (f->imlec_golge ? 0u : f->xoff);
	uint32_t ybase_off = f->imlec_golge ? 0u : f->yoff;

	if (sh > (int)KK_FB_MAX_DIM)
		sh = (int)KK_FB_MAX_DIM;

	while (dy < dy1) {
		uint32_t sx_list[4];
		uint32_t sx_cnt = 0;
		uint32_t dy_end = dy;

		while (dy_end < dy1) {
			uint32_t sx = f->map_y[dy_end];
			if (sx_cnt == 0 || sx != sx_list[sx_cnt - 1]) {
				if (sx_cnt >= 4)
					break;
				sx_list[sx_cnt++] = sx;
			}
			dy_end++;
		}

		int birebir_x = ((int)out_w == sh && f->map_x[0] == (uint16_t)(sh - 1) && f->map_x[out_w - 1u] == 0u);

		if (sx_cnt == 4 && sx_list[1] == sx_list[0] + 1 &&
		    sx_list[2] == sx_list[0] + 2 && sx_list[3] == sx_list[0] + 3 &&
		    (sx_list[0] & 1u) == 0u) {
			uint32_t sx0 = sx_list[0];
			uint32_t cx0 = sx0 >> 1;

			for (int sy = 0; sy < sh; sy++) {
				const uint8_t *yr = k->y + (size_t)sy * (size_t)k->sy + sx0;
				int cy = sy >> 1;
				int di = birebir_x ? (sh - 1 - sy) : sy;
				uint8_t u0, v0, u1, v1;

				if (k->fmt == KK_FMT_I420) {
					const uint8_t *ur = k->u + (size_t)cy * (size_t)k->su + cx0;
					const uint8_t *vr = k->v + (size_t)cy * (size_t)k->sv + cx0;
					u0 = ur[0]; v0 = vr[0];
					u1 = ur[1]; v1 = vr[1];
				} else {
					const uint8_t *uvr = k->u + (size_t)cy * (size_t)k->su + cx0 * 2u;
					u0 = uvr[0]; v0 = uvr[1];
					u1 = uvr[2]; v1 = uvr[3];
				}
				int32_t rv0 = f->lut_rv[v0], g0 = f->lut_gu[u0] + f->lut_gv[v0], bu0 = f->lut_bu[u0];
				int32_t rv1 = f->lut_rv[v1], g1 = f->lut_gu[u1] + f->lut_gv[v1], bu1 = f->lut_bu[u1];
				int32_t y0 = f->lut_y[yr[0]];
				int32_t y1 = f->lut_y[yr[1]];
				int32_t y2 = f->lut_y[yr[2]];
				int32_t y3 = f->lut_y[yr[3]];

				col[0][di] = 0xff000000u | ((uint32_t)clip[(y0 + rv0) >> 8] << 16) |
					     ((uint32_t)clip[(y0 + g0) >> 8] << 8) | clip[(y0 + bu0) >> 8];
				col[1][di] = 0xff000000u | ((uint32_t)clip[(y1 + rv0) >> 8] << 16) |
					     ((uint32_t)clip[(y1 + g0) >> 8] << 8) | clip[(y1 + bu0) >> 8];
				col[2][di] = 0xff000000u | ((uint32_t)clip[(y2 + rv1) >> 8] << 16) |
					     ((uint32_t)clip[(y2 + g1) >> 8] << 8) | clip[(y2 + bu1) >> 8];
				col[3][di] = 0xff000000u | ((uint32_t)clip[(y3 + rv1) >> 8] << 16) |
					     ((uint32_t)clip[(y3 + g1) >> 8] << 8) | clip[(y3 + bu1) >> 8];
			}
		} else {
			for (int sy = 0; sy < sh; sy++) {
				const uint8_t *yr = k->y + (size_t)sy * (size_t)k->sy;
				int cy = sy >> 1;
				int di = birebir_x ? (sh - 1 - sy) : sy;
				const uint8_t *ur = k->u + (size_t)cy * (size_t)k->su;
				const uint8_t *vr = (k->fmt == KK_FMT_I420) ? (k->v + (size_t)cy * (size_t)k->sv) : NULL;

				for (uint32_t c = 0; c < sx_cnt; c++) {
					uint32_t sx = sx_list[c];
					uint32_t cx = sx >> 1;
					int32_t yv = f->lut_y[yr[sx]];
					uint8_t u, v;
					if (k->fmt == KK_FMT_I420) {
						u = ur[cx]; v = vr[cx];
					} else {
						u = ur[cx * 2u]; v = ur[cx * 2u + 1u];
					}
					col[c][di] = 0xff000000u |
						     ((uint32_t)clip[(yv + f->lut_rv[v]) >> 8] << 16) |
						     ((uint32_t)clip[(yv + f->lut_gu[u] + f->lut_gv[v]) >> 8] << 8) |
						     clip[(yv + f->lut_bu[u]) >> 8];
				}
			}
		}

		uint32_t c_idx = 0;
		uint32_t prev_sx = 0xffffffffu;
		const uint32_t *yaz_satir = row_buf;
		for (uint32_t d = dy; d < dy_end; d++) {
			uint32_t sx = f->map_y[d];
			uint8_t *dst = f->p + (size_t)(f->oy + d + ybase_off) * f->satir + (size_t)xbase * 4u;

			if (sx != prev_sx) {
				while (c_idx + 1 < sx_cnt && sx_list[c_idx] != sx)
					c_idx++;
				if (birebir_x) {
					yaz_satir = col[c_idx];
				} else {
					const uint32_t *src_col = col[c_idx];
					for (uint32_t dx = 0; dx < out_w; dx++)
						row_buf[dx] = src_col[f->map_x[dx]];
					yaz_satir = row_buf;
				}
				prev_sx = sx;
			}
			memcpy(dst, yaz_satir, satir_bayt);
		}
		dy = dy_end;
	}
}

static inline void kk_fb_bant_dikey(const struct kk_fb_sunum *f, const struct kk_yuv_kare *k,
				    uint32_t dy0, uint32_t dy1)
{
	const uint8_t *clip = f->clip + 384;
	uint32_t row_buf[KK_FB_MAX_DIM];
	uint32_t out_w = f->out_w;
	size_t satir_bayt = (size_t)out_w * 4u;
	uint32_t xbase = f->ox + (f->imlec_golge ? 0u : f->xoff);
	uint32_t ybase_off = f->imlec_golge ? 0u : f->yoff;
	uint32_t prev_sy = 0xffffffffu;

	for (uint32_t dy = dy0; dy < dy1; dy++) {
		uint32_t sy = f->map_y[dy];
		uint8_t *dst = f->p + (size_t)(f->oy + dy + ybase_off) * f->satir + (size_t)xbase * 4u;

		if (sy != prev_sy) {
			uint32_t cy = sy >> 1;
			const uint8_t *yrow = k->y + (size_t)sy * (size_t)k->sy;
			if (k->fmt == KK_FMT_I420) {
				const uint8_t *urow = k->u + (size_t)cy * (size_t)k->su;
				const uint8_t *vrow = k->v + (size_t)cy * (size_t)k->sv;
				for (uint32_t dx = 0; dx < out_w; dx++) {
					uint32_t sx = f->map_x[dx];
					uint32_t cx = sx >> 1;
					int32_t yv = f->lut_y[yrow[sx]];
					uint8_t u = urow[cx], v = vrow[cx];
					row_buf[dx] = 0xff000000u |
						      ((uint32_t)clip[(yv + f->lut_rv[v]) >> 8] << 16) |
						      ((uint32_t)clip[(yv + f->lut_gu[u] + f->lut_gv[v]) >> 8] << 8) |
						      clip[(yv + f->lut_bu[u]) >> 8];
				}
			} else {
				const uint8_t *uvrow = k->u + (size_t)cy * (size_t)k->su;
				for (uint32_t dx = 0; dx < out_w; dx++) {
					uint32_t sx = f->map_x[dx];
					uint32_t cx = (sx >> 1) * 2u;
					int32_t yv = f->lut_y[yrow[sx]];
					uint8_t u = uvrow[cx], v = uvrow[cx + 1u];
					row_buf[dx] = 0xff000000u |
						      ((uint32_t)clip[(yv + f->lut_rv[v]) >> 8] << 16) |
						      ((uint32_t)clip[(yv + f->lut_gu[u] + f->lut_gv[v]) >> 8] << 8) |
						      clip[(yv + f->lut_bu[u]) >> 8];
				}
			}
			prev_sy = sy;
		}
		memcpy(dst, row_buf, satir_bayt);
	}
}

static inline void kk_fb_bant_kos(const struct kk_fb_sunum *f, const struct kk_yuv_kare *k, int id)
{
	uint32_t dy0 = (f->out_h * (uint32_t)id) / KK_FB_BANT_SAY;
	uint32_t dy1 = (f->out_h * (uint32_t)(id + 1)) / KK_FB_BANT_SAY;

	if (dy0 >= dy1)
		return;
	if (f->yatay)
		kk_fb_bant_yatay(f, k, dy0, dy1);
	else
		kk_fb_bant_dikey(f, k, dy0, dy1);
}

static inline void *kk_fb_isci_dongu(void *arg)
{
	struct kk_fb_isci_arg *ia = (struct kk_fb_isci_arg *)arg;
	struct kk_fb_sunum *f = ia->f;
	int id = ia->id;
	unsigned long son_is = 0;

	for (;;) {
		pthread_mutex_lock(&f->mtx);
		while (!f->dur && f->is_no == son_is)
			pthread_cond_wait(&f->cv_bas, &f->mtx);
		if (f->dur) {
			pthread_mutex_unlock(&f->mtx);
			break;
		}
		son_is = f->is_no;
		const struct kk_yuv_kare *k = f->aktif_k;
		pthread_mutex_unlock(&f->mtx);

		kk_fb_bant_kos(f, k, id);

		pthread_mutex_lock(&f->mtx);
		f->biten++;
		if (f->biten >= KK_FB_BANT_SAY - 1)
			pthread_cond_signal(&f->cv_bit);
		pthread_mutex_unlock(&f->mtx);
	}
	return NULL;
}

static inline int kk_fb_ac(struct kk_fb_sunum *f, int yatay, int drm_iste, int vsync_iste,
			   enum kk_olcek_kip olcek, int imlec_golge)
{
	struct fb_fix_screeninfo fx;
	struct fb_var_screeninfo vr;
	const char *yl = getenv("KK_FB");

	memset(f, 0, sizeof(*f));
	f->fd = -1;
	f->drm_fd = -1;
	f->front_idx = -1;
	f->yatay = (yatay == 2) ? 2 : (yatay ? 1 : 0);
	f->son_yatay = -1;
	f->olcek = olcek;
	f->vsync_etkin = vsync_iste ? 1 : 0;
	f->imlec_golge = imlec_golge ? 1 : 0;
	kk_fb_lut_kur(f);

	if (drm_iste && !getenv("KK_FB_SINAMA") && (!yl || !yl[0])) {
		if (kk_drm_ac_ic(f) == 0)
			goto golge;
	}

	if (!yl || !yl[0])
		yl = "/dev/fb0";
	f->fd = open(yl, getenv("KK_FB_SINAMA") ? (O_RDWR | O_CREAT | O_CLOEXEC) : (O_RDWR | O_CLOEXEC), 0644);
	if (f->fd < 0)
		return -1;
	if (ioctl(f->fd, FBIOGET_FSCREENINFO, &fx) == 0 && ioctl(f->fd, FBIOGET_VSCREENINFO, &vr) == 0) {
		if (vr.bits_per_pixel != 32 || vr.xres == 0 || vr.yres == 0 ||
		    vr.xres > KK_FB_MAX_DIM || vr.yres > KK_FB_MAX_DIM) {
			close(f->fd);
			f->fd = -1;
			return -1;
		}
		f->fb_satir = fx.line_length;
		f->satir = fx.line_length;
		f->boy = fx.smem_len;
		f->w = vr.xres;
		f->h = vr.yres;
		f->xoff = vr.xoffset;
		f->yoff = vr.yoffset;
	} else if (getenv("KK_FB_SINAMA")) {
		f->w = 1080u;
		f->h = 2312u;
		f->fb_satir = f->w * 4u;
		f->satir = f->fb_satir;
		f->boy = (size_t)f->fb_satir * f->h;
		if (ftruncate(f->fd, (off_t)f->boy) < 0) {
			close(f->fd);
			f->fd = -1;
			return -1;
		}
	} else {
		close(f->fd);
		f->fd = -1;
		return -1;
	}
	f->fb_map = (uint8_t *)mmap(NULL, f->boy, PROT_READ | PROT_WRITE, MAP_SHARED, f->fd, 0);
	if (f->fb_map == MAP_FAILED) {
		f->fb_map = NULL;
		close(f->fd);
		f->fd = -1;
		return -1;
	}
	f->p = f->fb_map;

golge:
	if (f->imlec_golge) {
		f->arka_satir = f->w * 4u;
		f->arka_rgb = (uint8_t *)malloc((size_t)f->arka_satir * f->h);
		if (f->arka_rgb)
			kk_fb_tampon_siyahla(f->arka_rgb, f->arka_satir, f->w, f->h);
		else
			f->imlec_golge = 0;
	}

	pthread_mutex_init(&f->mtx, NULL);
	pthread_cond_init(&f->cv_bas, NULL);
	pthread_cond_init(&f->cv_bit, NULL);
	f->havuz_acik = 1;
	for (int i = 0; i < KK_FB_BANT_SAY - 1; i++) {
		f->iarg[i].f = f;
		f->iarg[i].id = i + 1;
		if (pthread_create(&f->isci[i], NULL, kk_fb_isci_dongu, &f->iarg[i]) != 0) {
			pthread_mutex_lock(&f->mtx);
			f->dur = 1;
			pthread_cond_broadcast(&f->cv_bas);
			pthread_mutex_unlock(&f->mtx);
			for (int j = 0; j < i; j++)
				pthread_join(f->isci[j], NULL);
			pthread_cond_destroy(&f->cv_bit);
			pthread_cond_destroy(&f->cv_bas);
			pthread_mutex_destroy(&f->mtx);
			f->havuz_acik = 0;
			break;
		}
	}
	return 0;
}

static inline void kk_fb_kapat(struct kk_fb_sunum *f)
{
	if (!f)
		return;
	if (f->havuz_acik) {
		pthread_mutex_lock(&f->mtx);
		f->dur = 1;
		pthread_cond_broadcast(&f->cv_bas);
		pthread_mutex_unlock(&f->mtx);
		for (int i = 0; i < KK_FB_BANT_SAY - 1; i++)
			pthread_join(f->isci[i], NULL);
		pthread_cond_destroy(&f->cv_bit);
		pthread_cond_destroy(&f->cv_bas);
		pthread_mutex_destroy(&f->mtx);
		f->havuz_acik = 0;
	}
	if (f->drm_aktif)
		kk_drm_kapat_ic(f);
	if (f->fb_map) {
		munmap(f->fb_map, f->boy);
		f->fb_map = NULL;
	}
	f->p = NULL;
	free(f->arka_rgb);
	f->arka_rgb = NULL;
	if (f->fd >= 0) {
		close(f->fd);
		f->fd = -1;
	}
}

static inline void kk_fb_geometri_kur(struct kk_fb_sunum *f, int sw, int sh)
{
	uint32_t rw = f->yatay ? (uint32_t)sh : (uint32_t)sw;
	uint32_t rh = f->yatay ? (uint32_t)sw : (uint32_t)sh;
	uint32_t src_x0 = 0, src_y0 = 0, src_cw = (uint32_t)sw, src_ch = (uint32_t)sh;
	uint32_t dx, dy;

	if (f->olcek == KK_OLCEK_UZAT) {
		f->out_w = f->w;
		f->out_h = f->h;
	} else if (f->olcek == KK_OLCEK_PANEL) {
		f->out_w = f->w;
		f->out_h = f->h;
		if (f->panel.kurulu && f->panel.aktif_ch > 0 &&
		    f->panel.aktif_y0 + f->panel.aktif_ch <= (uint32_t)sh) {
			src_y0 = f->panel.aktif_y0;
			src_ch = f->panel.aktif_ch;
		}
	} else if (f->olcek == KK_OLCEK_DOLDUR) {
		f->out_w = f->w;
		f->out_h = f->h;
		if ((uint64_t)f->w * rh < (uint64_t)f->h * rw) {
			uint32_t yeni_rw = (uint32_t)(((uint64_t)f->w * rh + f->h / 2u) / f->h);
			if (yeni_rw < 1u) yeni_rw = 1u;
			if (yeni_rw > rw) yeni_rw = rw;
			if (f->yatay) {
				src_ch = yeni_rw;
				src_y0 = ((uint32_t)sh - src_ch) / 2u;
			} else {
				src_cw = yeni_rw;
				src_x0 = ((uint32_t)sw - src_cw) / 2u;
			}
		} else if ((uint64_t)f->w * rh > (uint64_t)f->h * rw) {
			uint32_t yeni_rh = (uint32_t)(((uint64_t)f->h * rw + f->w / 2u) / f->w);
			if (yeni_rh < 1u) yeni_rh = 1u;
			if (yeni_rh > rh) yeni_rh = rh;
			if (f->yatay) {
				src_cw = yeni_rh;
				src_x0 = ((uint32_t)sw - src_cw) / 2u;
			} else {
				src_ch = yeni_rh;
				src_y0 = ((uint32_t)sh - src_ch) / 2u;
			}
		}
	} else {
		if ((uint64_t)f->w * rh <= (uint64_t)f->h * rw) {
			f->out_w = f->w;
			f->out_h = (uint32_t)(((uint64_t)f->w * rh) / rw);
		} else {
			f->out_h = f->h;
			f->out_w = (uint32_t)(((uint64_t)f->h * rw) / rh);
		}
	}
	if (f->out_w == 0) f->out_w = 1;
	if (f->out_h == 0) f->out_h = 1;
	f->ox = (f->w - f->out_w) / 2u;
	f->oy = (f->h - f->out_h) / 2u;
	f->src_x0 = src_x0;
	f->src_y0 = src_y0;
	f->src_cw = src_cw;
	f->src_ch = src_ch;

	if (f->yatay == 1) {
		for (dy = 0; dy < f->out_h; dy++)
			f->map_y[dy] = (uint16_t)(src_x0 + (((uint64_t)dy * src_cw) / f->out_h));
		for (dx = 0; dx < f->out_w; dx++)
			f->map_x[dx] = (uint16_t)((src_y0 + src_ch - 1u) - (((uint64_t)dx * src_ch) / f->out_w));
	} else if (f->yatay == 2) {
		for (dy = 0; dy < f->out_h; dy++)
			f->map_y[dy] = (uint16_t)((src_x0 + src_cw - 1u) - (((uint64_t)dy * src_cw) / f->out_h));
		for (dx = 0; dx < f->out_w; dx++)
			f->map_x[dx] = (uint16_t)(src_y0 + (((uint64_t)dx * src_ch) / f->out_w));
	} else {
		for (dx = 0; dx < f->out_w; dx++)
			f->map_x[dx] = (uint16_t)(src_x0 + (((uint64_t)dx * src_cw) / f->out_w));
		for (dy = 0; dy < f->out_h; dy++)
			f->map_y[dy] = (uint16_t)(src_y0 + (((uint64_t)dy * src_ch) / f->out_h));
	}
	f->son_sw = sw;
	f->son_sh = sh;
	f->son_yatay = f->yatay;
	f->son_olcek = f->olcek;
	if (f->drm_aktif)
		kk_drm_flip_bekle(f);
	kk_fb_siyah(f);
	f->siyah_temiz = 1;
}

static inline void kk_fb_vsync_bekle(struct kk_fb_sunum *f)
{
	if (!f)
		return;
	if (f->drm_aktif) {
		if (f->drm_nbuf < 3)
			kk_drm_flip_bekle(f);
	} else if (f->vsync_etkin && f->fd >= 0 && !getenv("KK_FB_SINAMA")) {
		uint32_t arg = 0;
		ioctl(f->fd, FBIO_WAITFORVSYNC, &arg);
	}
}

/* G150 B3: Golgeden (cached DRAM) hedef WC/fb tamponuna bir dikdortgeni onar */
static inline void kk_fb_kutu_onar(const struct kk_fb_sunum *f, uint8_t *dst_base,
				   uint32_t dst_satir, uint32_t dst_xoff, uint32_t dst_yoff,
				   const struct kk_imlec_kutu *kt)
{
	if (!f->arka_rgb || !kt || !kt->gecerli || kt->x0 >= kt->x1 || kt->y0 >= kt->y1)
		return;
	size_t sb = (size_t)(kt->x1 - kt->x0) * 4u;
	for (uint32_t y = kt->y0; y < kt->y1; y++) {
		const uint8_t *src = f->arka_rgb + (size_t)y * f->arka_satir + (size_t)kt->x0 * 4u;
		uint8_t *dst = dst_base + (size_t)(y + dst_yoff) * dst_satir + (size_t)(kt->x0 + dst_xoff) * 4u;
		memcpy(dst, src, sb);
	}
}

/* G150 B3: Imleci cached arka_rgb ustune alpha-blend ederek hedef WC/fb tamponuna bas */
static inline void kk_fb_imlec_bas(const struct kk_fb_sunum *f, uint8_t *dst_base,
				   uint32_t dst_satir, uint32_t dst_xoff, uint32_t dst_yoff,
				   const struct kk_imlec_goruntu *im, struct kk_imlec_kutu *yeni_kt)
{
	yeni_kt->gecerli = 0;
	if (!f->arka_rgb || !im || !im->gorunur || !im->w || !im->h ||
	    f->son_sw <= 0 || f->son_sh <= 0 || !f->src_cw || !f->src_ch)
		return;

	/* Video uzayinda imlec kutusunu kaynak kirpma penceresiyle kesistir */
	int sx0 = im->x;
	int sy0 = im->y;
	int sx1 = im->x + (int)im->w;
	int sy1 = im->y + (int)im->h;
	int cx0 = (int)f->src_x0;
	int cy0 = (int)f->src_y0;
	int cx1 = (int)(f->src_x0 + f->src_cw);
	int cy1 = (int)(f->src_y0 + f->src_ch);

	if (sx0 < cx0) sx0 = cx0;
	if (sy0 < cy0) sy0 = cy0;
	if (sx1 > cx1) sx1 = cx1;
	if (sy1 > cy1) sy1 = cy1;
	if (sx0 >= sx1 || sy0 >= sy1)
		return;

	uint32_t dx0, dx1, dy0, dy1;
	if (f->yatay == 1) {
		/* dy -> sx (artan), dx -> sy (azalan) */
		dy0 = (uint32_t)(((uint64_t)(sx0 - cx0) * f->out_h) / f->src_cw);
		dy1 = (uint32_t)(((uint64_t)(sx1 - cx0) * f->out_h + f->src_cw - 1u) / f->src_cw);
		dx0 = (uint32_t)(((uint64_t)(cy1 - sy1) * f->out_w) / f->src_ch);
		dx1 = (uint32_t)(((uint64_t)(cy1 - sy0) * f->out_w + f->src_ch - 1u) / f->src_ch);
	} else if (f->yatay == 2) {
		/* 270° CW (kablo solda): dy -> sx (azalan), dx -> sy (artan) */
		dy0 = (uint32_t)(((uint64_t)(cx1 - sx1) * f->out_h) / f->src_cw);
		dy1 = (uint32_t)(((uint64_t)(cx1 - sx0) * f->out_h + f->src_cw - 1u) / f->src_cw);
		dx0 = (uint32_t)(((uint64_t)(sy0 - cy0) * f->out_w) / f->src_ch);
		dx1 = (uint32_t)(((uint64_t)(sy1 - cy0) * f->out_w + f->src_ch - 1u) / f->src_ch);
	} else {
		dx0 = (uint32_t)(((uint64_t)(sx0 - cx0) * f->out_w) / f->src_cw);
		dx1 = (uint32_t)(((uint64_t)(sx1 - cx0) * f->out_w + f->src_cw - 1u) / f->src_cw);
		dy0 = (uint32_t)(((uint64_t)(sy0 - cy0) * f->out_h) / f->src_ch);
		dy1 = (uint32_t)(((uint64_t)(sy1 - cy0) * f->out_h + f->src_ch - 1u) / f->src_ch);
	}
	if (dx1 > f->out_w) dx1 = f->out_w;
	if (dy1 > f->out_h) dy1 = f->out_h;
	if (dx0 >= dx1 || dy0 >= dy1)
		return;

	uint32_t row_tmp[KK_FB_MAX_DIM];
	uint32_t rw = dx1 - dx0;
	size_t sb = (size_t)rw * 4u;

	for (uint32_t dy = dy0; dy < dy1; dy++) {
		uint32_t ey = f->oy + dy;
		const uint32_t *bg_row = (const uint32_t *)(f->arka_rgb + (size_t)ey * f->arka_satir) + (f->ox + dx0);
		for (uint32_t i = 0; i < rw; i++) {
			uint32_t dx = dx0 + i;
			uint32_t sx = f->yatay ? f->map_y[dy] : f->map_x[dx];
			uint32_t sy = f->yatay ? f->map_x[dx] : f->map_y[dy];
			int ix = (int)sx - (int)im->x;
			int iy = (int)sy - (int)im->y;
			uint32_t bg = bg_row[i];

			if (ix < 0 || ix >= (int)im->w || iy < 0 || iy >= (int)im->h) {
				row_tmp[i] = bg;
				continue;
			}
			uint32_t sp = im->piksel[(size_t)iy * im->w + (size_t)ix];
			uint32_t a = sp >> 24;
			if (a == 0u) {
				row_tmp[i] = bg;
			} else if (a == 255u) {
				row_tmp[i] = 0xff000000u | (sp & 0x00ffffffu);
			} else {
				uint32_t ia = 255u - a;
				uint32_t sr = (sp >> 16) & 0xffu, sg = (sp >> 8) & 0xffu, sb_c = sp & 0xffu;
				uint32_t br = (bg >> 16) & 0xffu, bg_c = (bg >> 8) & 0xffu, bb = bg & 0xffu;
				uint32_t r = (sr * a + br * ia + 127u) / 255u;
				uint32_t g = (sg * a + bg_c * ia + 127u) / 255u;
				uint32_t b = (sb_c * a + bb * ia + 127u) / 255u;
				row_tmp[i] = 0xff000000u | (r << 16) | (g << 8) | b;
			}
		}
		uint8_t *dst = dst_base + (size_t)(ey + dst_yoff) * dst_satir + (size_t)(f->ox + dx0 + dst_xoff) * 4u;
		memcpy(dst, row_tmp, sb);
	}

	yeni_kt->gecerli = 1;
	yeni_kt->x0 = f->ox + dx0;
	yeni_kt->y0 = f->oy + dy0;
	yeni_kt->x1 = f->ox + dx1;
	yeni_kt->y1 = f->oy + dy1;
}

static inline void kk_fb_drm_flip_et(struct kk_fb_sunum *f, int back, unsigned long long *vbl_ek_us)
{
	if (!f->drm_aktif)
		return;
	if (f->drm_nbuf >= 3 && f->flip_bekliyor) {
		struct timespec ts0, ts1;
		clock_gettime(CLOCK_MONOTONIC, &ts0);
		kk_drm_flip_bekle(f);
		clock_gettime(CLOCK_MONOTONIC, &ts1);
		if (vbl_ek_us) {
			long long du = (long long)(ts1.tv_sec - ts0.tv_sec) * 1000000LL +
				       (long long)(ts1.tv_nsec - ts0.tv_nsec) / 1000LL;
			if (du > 0) *vbl_ek_us += (unsigned long long)du;
		}
	}
	struct drm_mode_crtc_page_flip pf;
	memset(&pf, 0, sizeof(pf));
	pf.crtc_id = f->crtc_id;
	pf.fb_id = f->dbuf[back].fb_id;
	pf.flags = DRM_MODE_PAGE_FLIP_EVENT;
	if (ioctl(f->drm_fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf) == 0) {
		f->front_idx = back;
		f->next_idx = (back + 1) % f->drm_nbuf;
		f->flip_bekliyor = 1;
		f->flip_say++;
	}
}

static inline void kk_fb_golgeden_aktar(struct kk_fb_sunum *f, int back,
					const struct kk_imlec_goruntu *im)
{
	uint8_t *dst_base = f->drm_aktif ? f->dbuf[back].map : f->fb_map;
	uint32_t dst_satir = f->drm_aktif ? f->dbuf[back].pitch : f->fb_satir;
	uint32_t dxoff = f->drm_aktif ? 0u : f->xoff;
	uint32_t dyoff = f->drm_aktif ? 0u : f->yoff;

	if (!dst_base || !f->arka_rgb)
		return;

	if (f->dbuf_nesil[back] == f->vid_nesil && f->vid_nesil > 0) {
		/* Bu tampon zaten guncel video karesini tasiyor: yalniz eski imlec kutusunu onar (< 0.1 ms) */
		kk_fb_kutu_onar(f, dst_base, dst_satir, dxoff, dyoff, &f->dbuf_kutu[back]);
	} else {
		/* Aktif video bandini golgeden hedef tampona kopyala */
		size_t sb = (size_t)f->out_w * 4u;
		for (uint32_t dy = 0; dy < f->out_h; dy++) {
			uint32_t ey = f->oy + dy;
			const uint8_t *src = f->arka_rgb + (size_t)ey * f->arka_satir + (size_t)f->ox * 4u;
			uint8_t *dst = dst_base + (size_t)(ey + dyoff) * dst_satir + (size_t)(f->ox + dxoff) * 4u;
			memcpy(dst, src, sb);
		}
		f->dbuf_nesil[back] = f->vid_nesil;
	}
	kk_fb_imlec_bas(f, dst_base, dst_satir, dxoff, dyoff, im, &f->dbuf_kutu[back]);
}

static inline void kk_fb_ciz_imlecli(struct kk_fb_sunum *f, const struct kk_yuv_kare *k,
				     const struct kk_imlec_goruntu *im,
				     unsigned long long *vbl_ek_us)
{
	int back = 0;

	if (!f || !k || k->w <= 0 || k->h <= 0)
		return;
	if (!f->drm_aktif && !f->fb_map)
		return;
	int panel_deg = (f->olcek == KK_OLCEK_PANEL) ? kk_panel_serit_tara(&f->panel, k) : 0;
	if (panel_deg || k->w != f->son_sw || k->h != f->son_sh || f->olcek != f->son_olcek || f->yatay != f->son_yatay || !f->siyah_temiz)
		kk_fb_geometri_kur(f, k->w, k->h);

	if (f->drm_aktif) {
		if (f->drm_nbuf < 3)
			kk_drm_flip_bekle(f);
		back = f->next_idx % f->drm_nbuf;
	}

	if (f->imlec_golge && f->arka_rgb) {
		f->p = f->arka_rgb;
		f->satir = f->arka_satir;
	} else if (f->drm_aktif) {
		f->p = f->dbuf[back].map;
		f->satir = f->dbuf[back].pitch;
	} else {
		f->p = f->fb_map;
		f->satir = f->fb_satir;
	}

	if (f->havuz_acik) {
		pthread_mutex_lock(&f->mtx);
		f->aktif_k = k;
		f->biten = 0;
		f->is_no++;
		pthread_cond_broadcast(&f->cv_bas);
		pthread_mutex_unlock(&f->mtx);

		kk_fb_bant_kos(f, k, 0);

		pthread_mutex_lock(&f->mtx);
		while (f->biten < KK_FB_BANT_SAY - 1)
			pthread_cond_wait(&f->cv_bit, &f->mtx);
		pthread_mutex_unlock(&f->mtx);
	} else {
		if (f->yatay)
			kk_fb_bant_yatay(f, k, 0, f->out_h);
		else
			kk_fb_bant_dikey(f, k, 0, f->out_h);
	}

	if (f->imlec_golge && f->arka_rgb) {
		f->vid_nesil++;
		kk_fb_golgeden_aktar(f, back, im);
	}

	kk_fb_drm_flip_et(f, back, vbl_ek_us);
}

static inline void kk_fb_ciz(struct kk_fb_sunum *f, const struct kk_yuv_kare *k, unsigned long long *vbl_ek_us)
{
	kk_fb_ciz_imlecli(f, k, NULL, vbl_ek_us);
}

/* G150 B3: Yeni video karesi olmadan yalniz imleci guncelle ve 60 Hz flip et (< 0.2 ms) */
static inline int kk_fb_imlec_guncelle(struct kk_fb_sunum *f, const struct kk_imlec_goruntu *im,
				       unsigned long long *vbl_ek_us)
{
	int back = 0;

	if (!f || !f->imlec_golge || !f->arka_rgb || f->vid_nesil == 0)
		return 0;
	if (!f->drm_aktif && !f->fb_map)
		return 0;
	if (f->drm_aktif) {
		if (f->drm_nbuf < 3)
			kk_drm_flip_bekle(f);
		back = f->next_idx % f->drm_nbuf;
	}
	kk_fb_golgeden_aktar(f, back, im);
	kk_fb_drm_flip_et(f, back, vbl_ek_us);
	return 1;
}

#endif /* KK_FB_SUNUM_H */
