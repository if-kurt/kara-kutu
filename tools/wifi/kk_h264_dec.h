/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G138 (MS-MICE E3): dlopen tabanli H.264 CPU cozucu sarmalayici.
 * - Birincil: libavcodec (.62/.61/.60/.59) + libavutil (.60/.59/.58/.57) — 4 is parcacikli NEON.
 * - Yedek: libopenh264 (.7/.6) — tek paketli CBP/Baseline cozucu.
 * - Derleme zamani harici .so bagi yok (yalniz -ldl); GLIBC <= 2.34 guvenli.
 */
#ifndef KK_H264_DEC_H
#define KK_H264_DEC_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <dlfcn.h>

enum kk_pix_fmt {
	KK_FMT_I420 = 0,
	KK_FMT_NV12 = 1
};

struct kk_yuv_kare {
	const uint8_t *y;
	const uint8_t *u;
	const uint8_t *v;
	int sy;
	int su;
	int sv;
	int w;
	int h;
	enum kk_pix_fmt fmt;
};

typedef void (*kk_kare_cb)(const struct kk_yuv_kare *kare, void *ctx);

/* FFmpeg ABI-sabit baslik gorunumleri (FFmpeg 5/6/7/8 ayni ofsetler) */
struct kk_avframe_bas {
	uint8_t *data[8];
	int linesize[8];
	uint8_t **extended_data;
	int width;
	int height;
	int nb_samples;
	int format;
};

struct kk_avpkt_bas {
	void *buf;
	int64_t pts;
	int64_t dts;
	uint8_t *data;
	int size;
};

/* OpenH264 C vtable ve yapilari */
struct kk_oh_sysmem {
	int w, h, fmt;
	int stride[2];
};

struct kk_oh_bufinfo {
	int status;
	unsigned long long in_ts;
	unsigned long long out_ts;
	struct kk_oh_sysmem sys;
	unsigned char *dst[3];
};

struct kk_oh_vprop {
	unsigned int size;
	int bs_type;
};

struct kk_oh_param {
	char *file_out;
	unsigned int cpu_load;
	unsigned char target_dq;
	int ec_idc;
	unsigned char parse_only;
	struct kk_oh_vprop vprop;
};

struct kk_oh_vtbl {
	long (*Initialize)(const struct kk_oh_vtbl **, const struct kk_oh_param *);
	long (*Uninitialize)(const struct kk_oh_vtbl **);
	int (*DecodeFrame)(const struct kk_oh_vtbl **, const unsigned char *, int, unsigned char **, int *, int *, int *);
	int (*DecodeFrameNoDelay)(const struct kk_oh_vtbl **, const unsigned char *, int, unsigned char **, struct kk_oh_bufinfo *);
	int (*DecodeFrame2)(const struct kk_oh_vtbl **, const unsigned char *, int, unsigned char **, struct kk_oh_bufinfo *);
	int (*FlushFrame)(const struct kk_oh_vtbl **, unsigned char **, struct kk_oh_bufinfo *);
};

struct kk_h264_dec {
	int tip; /* 0=yok, 1=libavcodec, 2=openh264 */
	char ad[32];
	unsigned long coz_hata;
	void *h_avc;
	void *h_avu;
	void *h_oh;

	/* libavcodec islevleri */
	const void *(*avcodec_find_decoder)(int id);
	void *(*avcodec_alloc_context3)(const void *codec);
	int (*avcodec_open2)(void *ctx, const void *codec, void **opts);
	void (*avcodec_free_context)(void **ctx);
	int (*avcodec_send_packet)(void *ctx, const void *pkt);
	int (*avcodec_receive_frame)(void *ctx, void *frame);
	void (*avcodec_flush_buffers)(void *ctx);
	void *(*av_packet_alloc)(void);
	void (*av_packet_free)(void **pkt);
	int (*av_new_packet)(void *pkt, int size);
	void (*av_packet_unref)(void *pkt);
	void *(*av_frame_alloc)(void);
	void (*av_frame_free)(void **frame);
	void (*av_frame_unref)(void *frame);
	int (*av_dict_set)(void **pm, const char *key, const char *val, int flags);
	void (*av_dict_free)(void **m);
	void (*av_log_set_level)(int level);

	int threads;
	int thread_tip;		/* 0=slice (low_delay), 1=frame (coklu kare) */
	void *av_ctx;
	void *av_pkt;
	void *av_frm;

	/* openh264 islevleri */
	long (*oh_create)(const struct kk_oh_vtbl ***);
	void (*oh_destroy)(const struct kk_oh_vtbl **);
	const struct kk_oh_vtbl **oh_dec;
};

static inline void *kk_dl_liste(const char *env_ad, const char *const *adlar)
{
	const char *e = env_ad ? getenv(env_ad) : NULL;
	int i;

	if (e && e[0]) {
		void *h = dlopen(e, RTLD_NOW | RTLD_LOCAL);
		if (h)
			return h;
	}
	for (i = 0; adlar[i]; i++) {
		void *h = dlopen(adlar[i], RTLD_NOW | RTLD_LOCAL);
		if (h)
			return h;
	}
	return NULL;
}

static inline int kk_h264_au_dilim_say(const uint8_t *au, size_t len)
{
	size_t i = 0;
	int dilim = 0;

	if (!au || len < 5)
		return 0;
	while (i + 4 <= len) {
		size_t sc = 0;
		if (au[i] == 0 && au[i + 1] == 0) {
			if (au[i + 2] == 1)
				sc = 3;
			else if (i + 4 < len && au[i + 2] == 0 && au[i + 3] == 1)
				sc = 4;
		}
		if (sc) {
			uint8_t nalu = au[i + sc] & 0x1Fu;
			if (nalu == 1u || nalu == 5u)
				dilim++;
			i += sc + 1;
		} else {
			i++;
		}
	}
	return dilim;
}

static inline int kk_h264_avc_ac_kip(struct kk_h264_dec *d, int threads, int frame_kip)
{
	static const char *const avu_ad[] = {
		"libavutil.so.60", "libavutil.so.59", "libavutil.so.58", "libavutil.so.57", "libavutil.so", NULL
	};
	static const char *const avc_ad[] = {
		"libavcodec.so.62", "libavcodec.so.61", "libavcodec.so.60", "libavcodec.so.59", "libavcodec.so", NULL
	};
	const void *codec;
	void *opts = NULL;
	char th_s[16];

	d->h_avu = kk_dl_liste("KK_MICE_AVUTIL", avu_ad);
	d->h_avc = kk_dl_liste("KK_MICE_AVCODEC", avc_ad);
	if (!d->h_avu || !d->h_avc)
		return -1;

	*(void **)&d->avcodec_find_decoder = dlsym(d->h_avc, "avcodec_find_decoder");
	*(void **)&d->avcodec_alloc_context3 = dlsym(d->h_avc, "avcodec_alloc_context3");
	*(void **)&d->avcodec_open2 = dlsym(d->h_avc, "avcodec_open2");
	*(void **)&d->avcodec_free_context = dlsym(d->h_avc, "avcodec_free_context");
	*(void **)&d->avcodec_send_packet = dlsym(d->h_avc, "avcodec_send_packet");
	*(void **)&d->avcodec_receive_frame = dlsym(d->h_avc, "avcodec_receive_frame");
	*(void **)&d->avcodec_flush_buffers = dlsym(d->h_avc, "avcodec_flush_buffers");
	*(void **)&d->av_packet_alloc = dlsym(d->h_avc, "av_packet_alloc");
	*(void **)&d->av_packet_free = dlsym(d->h_avc, "av_packet_free");
	*(void **)&d->av_new_packet = dlsym(d->h_avc, "av_new_packet");
	*(void **)&d->av_packet_unref = dlsym(d->h_avc, "av_packet_unref");
	*(void **)&d->av_frame_alloc = dlsym(d->h_avu, "av_frame_alloc");
	*(void **)&d->av_frame_free = dlsym(d->h_avu, "av_frame_free");
	*(void **)&d->av_frame_unref = dlsym(d->h_avu, "av_frame_unref");
	*(void **)&d->av_dict_set = dlsym(d->h_avu, "av_dict_set");
	*(void **)&d->av_dict_free = dlsym(d->h_avu, "av_dict_free");
	*(void **)&d->av_log_set_level = dlsym(d->h_avu, "av_log_set_level");

	if (!d->avcodec_find_decoder || !d->avcodec_alloc_context3 || !d->avcodec_open2 ||
	    !d->avcodec_free_context || !d->avcodec_send_packet || !d->avcodec_receive_frame ||
	    !d->av_packet_alloc || !d->av_packet_free || !d->av_new_packet || !d->av_packet_unref ||
	    !d->av_frame_alloc || !d->av_frame_free || !d->av_frame_unref)
		return -1;

	if (d->av_log_set_level)
		d->av_log_set_level(16); /* AV_LOG_ERROR */

	codec = d->avcodec_find_decoder(27); /* AV_CODEC_ID_H264 */
	if (!codec)
		return -1;
	d->av_ctx = d->avcodec_alloc_context3(codec);
	d->av_pkt = d->av_packet_alloc();
	d->av_frm = d->av_frame_alloc();
	if (!d->av_ctx || !d->av_pkt || !d->av_frm)
		return -1;

	if (d->av_dict_set) {
		if (threads < 1) threads = 1;
		if (threads > 8) threads = 8;
		snprintf(th_s, sizeof(th_s), "%d", threads);
		d->av_dict_set(&opts, "threads", th_s, 0);
		if (frame_kip) {
			d->av_dict_set(&opts, "thread_type", "frame", 0);
		} else {
			d->av_dict_set(&opts, "thread_type", "slice", 0);
			d->av_dict_set(&opts, "flags", "low_delay", 0);
			d->av_dict_set(&opts, "flags2", "fast", 0);
		}
	}
	if (d->avcodec_open2(d->av_ctx, codec, &opts) < 0) {
		if (opts && d->av_dict_free)
			d->av_dict_free(&opts);
		return -1;
	}
	if (opts && d->av_dict_free)
		d->av_dict_free(&opts);

	d->tip = 1;
	d->threads = threads;
	d->thread_tip = frame_kip ? 1 : 0;
	snprintf(d->ad, sizeof(d->ad), "libavcodec(%s:%d)", frame_kip ? "frame" : "slice", threads);
	return 0;
}

static inline int kk_h264_avc_ac(struct kk_h264_dec *d, int threads)
{
	return kk_h264_avc_ac_kip(d, threads, 0);
}

static inline int kk_h264_oh_ac(struct kk_h264_dec *d)
{
	static const char *const oh_ad[] = {
		"libopenh264.so.7", "libopenh264.so.6", "libopenh264.so", NULL
	};
	struct kk_oh_param p;

	d->h_oh = kk_dl_liste("KK_MICE_OPENH264", oh_ad);
	if (!d->h_oh)
		return -1;
	*(void **)&d->oh_create = dlsym(d->h_oh, "WelsCreateDecoder");
	*(void **)&d->oh_destroy = dlsym(d->h_oh, "WelsDestroyDecoder");
	if (!d->oh_create || !d->oh_destroy)
		return -1;
	if (d->oh_create(&d->oh_dec) != 0 || !d->oh_dec)
		return -1;

	memset(&p, 0, sizeof(p));
	p.ec_idc = 2; /* ERROR_CON_SLICE_COPY */
	p.vprop.size = (unsigned int)sizeof(p.vprop);
	p.vprop.bs_type = 0; /* VIDEO_BITSTREAM_AVC */
	if ((*d->oh_dec)->Initialize(d->oh_dec, &p) != 0) {
		d->oh_destroy(d->oh_dec);
		d->oh_dec = NULL;
		return -1;
	}
	d->tip = 2;
	snprintf(d->ad, sizeof(d->ad), "openh264");
	return 0;
}

static inline void kk_h264_kapat(struct kk_h264_dec *d)
{
	if (!d)
		return;
	if (d->tip == 1) {
		if (d->av_frm && d->av_frame_free) d->av_frame_free(&d->av_frm);
		if (d->av_pkt && d->av_packet_free) d->av_packet_free(&d->av_pkt);
		if (d->av_ctx && d->avcodec_free_context) d->avcodec_free_context(&d->av_ctx);
	} else if (d->tip == 2 && d->oh_dec) {
		(*d->oh_dec)->Uninitialize(d->oh_dec);
		d->oh_destroy(d->oh_dec);
		d->oh_dec = NULL;
	}
	if (d->h_avc) { dlclose(d->h_avc); d->h_avc = NULL; }
	if (d->h_avu) { dlclose(d->h_avu); d->h_avu = NULL; }
	if (d->h_oh) { dlclose(d->h_oh); d->h_oh = NULL; }
	d->tip = 0;
}

static inline int kk_h264_ac(struct kk_h264_dec *d, int threads)
{
	const char *tercih = getenv("KK_MICE_COZUCU");

	memset(d, 0, sizeof(*d));
	if (tercih && !strcmp(tercih, "openh264")) {
		if (kk_h264_oh_ac(d) == 0)
			return 0;
		kk_h264_kapat(d);
		return -1;
	}
	if (kk_h264_avc_ac(d, threads) == 0)
		return 0;
	kk_h264_kapat(d);
	if (kk_h264_oh_ac(d) == 0)
		return 0;
	kk_h264_kapat(d);
	return -1;
}

static inline int kk_h264_coz(struct kk_h264_dec *d, const uint8_t *au, size_t len,
			      kk_kare_cb cb, void *ctx)
{
	int adet = 0;

	if (!d || d->tip == 0)
		return 0;

	if (d->tip == 1) {
		int r;
		if (au && len > 0) {
			struct kk_avpkt_bas *pb = (struct kk_avpkt_bas *)d->av_pkt;
			if (d->av_new_packet(d->av_pkt, (int)len) < 0)
				return 0;
			memcpy(pb->data, au, len);
			r = d->avcodec_send_packet(d->av_ctx, d->av_pkt);
			d->av_packet_unref(d->av_pkt);
			if (r < 0) {
				d->coz_hata++;
				return 0;
			}
		} else {
			d->avcodec_send_packet(d->av_ctx, NULL); /* flush */
		}
		while (d->avcodec_receive_frame(d->av_ctx, d->av_frm) == 0) {
			const struct kk_avframe_bas *f = (const struct kk_avframe_bas *)d->av_frm;
			struct kk_yuv_kare k;

			if (f->width > 0 && f->height > 0 && f->data[0] && f->data[1]) {
				if (f->format == 0 || f->format == 12) { /* YUV420P / YUVJ420P */
					k.y = f->data[0]; k.u = f->data[1]; k.v = f->data[2];
					k.sy = f->linesize[0]; k.su = f->linesize[1]; k.sv = f->linesize[2];
					k.w = f->width; k.h = f->height; k.fmt = KK_FMT_I420;
					if (cb) cb(&k, ctx);
					adet++;
				} else if (f->format == 23) { /* NV12 */
					k.y = f->data[0]; k.u = f->data[1]; k.v = NULL;
					k.sy = f->linesize[0]; k.su = f->linesize[1]; k.sv = 0;
					k.w = f->width; k.h = f->height; k.fmt = KK_FMT_NV12;
					if (cb) cb(&k, ctx);
					adet++;
				}
			}
			d->av_frame_unref(d->av_frm);
		}
		return adet;
	}

	if (d->tip == 2 && d->oh_dec) {
		unsigned char *dst[3] = { NULL, NULL, NULL };
		struct kk_oh_bufinfo bi;
		int st;

		memset(&bi, 0, sizeof(bi));
		if (au && len > 0)
			st = (*d->oh_dec)->DecodeFrameNoDelay(d->oh_dec, au, (int)len, dst, &bi);
		else
			st = (*d->oh_dec)->FlushFrame(d->oh_dec, dst, &bi);
		if (st != 0)
			d->coz_hata++;
		if (st == 0 && bi.status == 1 && dst[0] && dst[1] && dst[2] &&
		    bi.sys.w > 0 && bi.sys.h > 0) {
			struct kk_yuv_kare k;
			k.y = dst[0]; k.u = dst[1]; k.v = dst[2];
			k.sy = bi.sys.stride[0]; k.su = bi.sys.stride[1]; k.sv = bi.sys.stride[1];
			k.w = bi.sys.w; k.h = bi.sys.h; k.fmt = KK_FMT_I420;
			if (cb) cb(&k, ctx);
			adet++;
		}
		return adet;
	}
	return 0;
}

static inline void kk_h264_sifirla(struct kk_h264_dec *d)
{
	if (!d)
		return;
	if (d->tip == 1 && d->av_ctx && d->avcodec_flush_buffers)
		d->avcodec_flush_buffers(d->av_ctx);
}

/* G150 B2 + G162 A2: Oturum ici bicim / thread_type degisiminde H.264 cozucu baglamini yeniden kur */
static inline int kk_h264_yeniden_kur_kip(struct kk_h264_dec *d, int frame_kip, int threads)
{
	if (!d)
		return -1;
	if (d->tip == 1 && d->avcodec_find_decoder && d->avcodec_alloc_context3 &&
	    d->avcodec_open2 && d->avcodec_free_context) {
		const void *codec = d->avcodec_find_decoder(27); /* AV_CODEC_ID_H264 */
		void *opts = NULL;
		char th_s[16];
		int th = threads > 0 ? threads : (d->threads > 0 ? d->threads : 4);

		if (!codec)
			return -1;
		if (d->av_ctx)
			d->avcodec_free_context(&d->av_ctx);
		d->av_ctx = d->avcodec_alloc_context3(codec);
		if (!d->av_ctx)
			return -1;
		if (d->av_dict_set) {
			if (th < 1) th = 1;
			if (th > 8) th = 8;
			snprintf(th_s, sizeof(th_s), "%d", th);
			d->av_dict_set(&opts, "threads", th_s, 0);
			if (frame_kip) {
				d->av_dict_set(&opts, "thread_type", "frame", 0);
			} else {
				d->av_dict_set(&opts, "thread_type", "slice", 0);
				d->av_dict_set(&opts, "flags", "low_delay", 0);
			}
		}
		int r = d->avcodec_open2(d->av_ctx, codec, &opts);
		if (opts && d->av_dict_free)
			d->av_dict_free(&opts);
		if (r >= 0) {
			d->threads = th;
			d->thread_tip = frame_kip ? 1 : 0;
			snprintf(d->ad, sizeof(d->ad), "libavcodec(%s:%d)", frame_kip ? "frame" : "slice", th);
		}
		return r < 0 ? -1 : 0;
	}
	if (d->tip == 2 && d->oh_dec && d->oh_create && d->oh_destroy) {
		struct kk_oh_param p;
		(*d->oh_dec)->Uninitialize(d->oh_dec);
		d->oh_destroy(d->oh_dec);
		d->oh_dec = NULL;
		if (d->oh_create(&d->oh_dec) != 0 || !d->oh_dec)
			return -1;
		memset(&p, 0, sizeof(p));
		p.ec_idc = 2;
		p.vprop.size = (unsigned int)sizeof(p.vprop);
		p.vprop.bs_type = 0;
		return ((*d->oh_dec)->Initialize(d->oh_dec, &p) == 0) ? 0 : -1;
	}
	return 0;
}

static inline int kk_h264_yeniden_kur(struct kk_h264_dec *d)
{
	return kk_h264_yeniden_kur_kip(d, d ? d->thread_tip : 0, d ? d->threads : 4);
}

#endif /* KK_H264_DEC_H */
