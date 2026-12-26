/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G154-A3: Panfrost (Mali-G51) + EGL/GBM + GLES2/3 GPU video sunucusu.
 * - YUV420 (I420 / NV12) -> BT.709 RGB + donanim bilinear olcekleme + 90° CW dondurme
 *   + Sığdır/Doldur/Uzat + B3 donanim imleci alpha-blend + DRM vsync PAGE_FLIP.
 * - Sifir derleme bagimliligi: libgbm.so.1, libEGL.so.1, libGLESv2.so.2 dlopen ile yuklenir;
 *   acilis basarisiz olursa cagirici otomatik CPU DRM/fb0 yoluna duser.
 * - Kural (G71): Panfrost aygitina unbind / force_suspend ASLA yapilmaz.
 */
#ifndef KK_GPU_SUNUM_H
#define KK_GPU_SUNUM_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <dlfcn.h>
#include <sys/ioctl.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include "kk_h264_dec.h"
#include "kk_imlec.h"
#include "kk_fb_sunum.h"
#include "kk_yan_panel.h"

/* Minimal GBM/EGL/GLES2 sabitleri (dis baslik gerekmez) */
#define KK_GBM_FMT_XRGB8888	0x34325258u
#define KK_GBM_USE_SCANOUT	(1u << 0)
#define KK_GBM_USE_RENDERING	(1u << 2)

#define KK_EGL_NO_DISPLAY	((void *)0)
#define KK_EGL_NO_CONTEXT	((void *)0)
#define KK_EGL_NO_SURFACE	((void *)0)
#define KK_EGL_OPENGL_ES_API	0x30A0
#define KK_EGL_SURFACE_TYPE	0x3033
#define KK_EGL_WINDOW_BIT	0x0004
#define KK_EGL_RED_SIZE		0x3024
#define KK_EGL_GREEN_SIZE	0x3023
#define KK_EGL_BLUE_SIZE	0x3022
#define KK_EGL_ALPHA_SIZE	0x3021
#define KK_EGL_RENDERABLE_TYPE	0x3040
#define KK_EGL_OPENGL_ES2_BIT	0x0004
#define KK_EGL_CONTEXT_CLIENT_V	0x3098
#define KK_EGL_NONE		0x3038
#define KK_EGL_NATIVE_VISUAL_ID	0x302E
#define KK_EGL_PLATFORM_GBM_KHR	0x31D7

#define KK_GL_TEXTURE_2D	0x0DE1u
#define KK_GL_TEXTURE0		0x84C0u
#define KK_GL_TEXTURE1		0x84C1u
#define KK_GL_TEXTURE2		0x84C2u
#define KK_GL_UNSIGNED_BYTE	0x1401u
#define KK_GL_FLOAT		0x1406u
#define KK_GL_LUMINANCE		0x1909u
#define KK_GL_LUMINANCE_ALPHA	0x190Au
#define KK_GL_RGBA		0x1908u
#define KK_GL_BGRA_EXT		0x80E1u
#define KK_GL_TEXTURE_MIN_FILT	0x2801u
#define KK_GL_TEXTURE_MAG_FILT	0x2800u
#define KK_GL_TEXTURE_WRAP_S	0x2802u
#define KK_GL_TEXTURE_WRAP_T	0x2803u
#define KK_GL_LINEAR		0x2601
#define KK_GL_CLAMP_TO_EDGE	0x812F
#define KK_GL_UNPACK_ALIGN	0x0CF5u
#define KK_GL_UNPACK_ROW_LEN	0x0CF2u
#define KK_GL_COLOR_BUFFER_BIT	0x00004000u
#define KK_GL_TRIANGLE_STRIP	0x0005u
#define KK_GL_FRAGMENT_SHADER	0x8B30u
#define KK_GL_VERTEX_SHADER	0x8B31u
#define KK_GL_COMPILE_STATUS	0x8B81u
#define KK_GL_LINK_STATUS	0x8B82u
#define KK_GL_BLEND		0x0BE2u
#define KK_GL_SRC_ALPHA		0x0302u
#define KK_GL_ONE_MINUS_SRCA	0x0303u
#define KK_GL_RENDERER		0x1F01u

union kk_gbm_bo_handle { void *ptr; int32_t s32; uint32_t u32; int64_t s64; uint64_t u64; };

struct kk_gpu_bo_fb {
	int drm_fd;
	uint32_t fb_id;
};

struct kk_gpu_sunum {
	int aktif;
	int drm_fd;
	uint32_t crtc_id;
	uint32_t orig_fb_id;
	uint32_t w, h;
	int yatay;
	enum kk_olcek_kip olcek;

	/* Geometri (UIBC eslemesi icin kk_fb_sunum ile ayni alanlar) */
	int son_sw, son_sh;
	int son_yatay;
	enum kk_pix_fmt son_fmt;
	enum kk_olcek_kip son_olcek;
	uint32_t src_x0, src_y0, src_cw, src_ch;
	uint32_t out_w, out_h, ox, oy;
	struct kk_panel_algi panel;

	/* dlopen taniticilari */
	void *dl_gbm, *dl_egl, *dl_gl;

	/* GBM */
	void *(*gbm_create_device)(int fd);
	void  (*gbm_device_destroy)(void *gbm);
	void *(*gbm_surface_create)(void *gbm, uint32_t w, uint32_t h, uint32_t fmt, uint32_t flags);
	void  (*gbm_surface_destroy)(void *surf);
	void *(*gbm_surface_lock_front_buffer)(void *surf);
	void  (*gbm_surface_release_buffer)(void *surf, void *bo);
	uint32_t (*gbm_bo_get_width)(void *bo);
	uint32_t (*gbm_bo_get_height)(void *bo);
	uint32_t (*gbm_bo_get_stride)(void *bo);
	union kk_gbm_bo_handle (*gbm_bo_get_handle)(void *bo);
	void *(*gbm_bo_get_user_data)(void *bo);
	void  (*gbm_bo_set_user_data)(void *bo, void *data, void (*destroy_cb)(void *bo, void *data));

	/* EGL */
	void *(*eglGetProcAddress)(const char *name);
	void *(*eglGetDisplay)(void *native_display);
	void *(*eglGetPlatformDisplay)(unsigned plat, void *native_display, const intptr_t *attr);
	unsigned (*eglInitialize)(void *dpy, int *maj, int *min);
	unsigned (*eglTerminate)(void *dpy);
	unsigned (*eglBindAPI)(unsigned api);
	unsigned (*eglChooseConfig)(void *dpy, const int *attr, void **cfgs, int sz, int *n);
	unsigned (*eglGetConfigAttrib)(void *dpy, void *cfg, int attr, int *val);
	void *(*eglCreateContext)(void *dpy, void *cfg, void *share, const int *attr);
	unsigned (*eglDestroyContext)(void *dpy, void *ctx);
	void *(*eglCreateWindowSurface)(void *dpy, void *cfg, void *win, const int *attr);
	unsigned (*eglDestroySurface)(void *dpy, void *surf);
	unsigned (*eglMakeCurrent)(void *dpy, void *draw, void *read, void *ctx);
	unsigned (*eglSwapBuffers)(void *dpy, void *surf);
	unsigned (*eglSwapInterval)(void *dpy, int interval);

	/* GLES2 */
	const unsigned char *(*glGetString)(unsigned name);
	void (*glViewport)(int x, int y, int w, int h);
	void (*glClearColor)(float r, float g, float b, float a);
	void (*glClear)(unsigned mask);
	void (*glEnable)(unsigned cap);
	void (*glDisable)(unsigned cap);
	void (*glBlendFunc)(unsigned s, unsigned d);
	void (*glPixelStorei)(unsigned pname, int param);
	void (*glGenTextures)(int n, unsigned *tex);
	void (*glDeleteTextures)(int n, const unsigned *tex);
	void (*glActiveTexture)(unsigned tex);
	void (*glBindTexture)(unsigned target, unsigned tex);
	void (*glTexParameteri)(unsigned target, unsigned pname, int param);
	void (*glTexImage2D)(unsigned target, int lvl, int ifmt, int w, int h, int b, unsigned fmt, unsigned type, const void *data);
	void (*glTexSubImage2D)(unsigned target, int lvl, int x, int y, int w, int h, unsigned fmt, unsigned type, const void *data);
	unsigned (*glCreateShader)(unsigned type);
	void (*glShaderSource)(unsigned sh, int cnt, const char *const *str, const int *len);
	void (*glCompileShader)(unsigned sh);
	void (*glGetShaderiv)(unsigned sh, unsigned pname, int *params);
	void (*glDeleteShader)(unsigned sh);
	unsigned (*glCreateProgram)(void);
	void (*glAttachShader)(unsigned p, unsigned s);
	void (*glBindAttribLocation)(unsigned p, unsigned idx, const char *name);
	void (*glLinkProgram)(unsigned p);
	void (*glGetProgramiv)(unsigned p, unsigned pname, int *params);
	void (*glDeleteProgram)(unsigned p);
	void (*glUseProgram)(unsigned p);
	int  (*glGetUniformLocation)(unsigned p, const char *name);
	void (*glUniform1i)(int loc, int v);
	void (*glVertexAttribPointer)(unsigned idx, int sz, unsigned type, unsigned char norm, int stride, const void *ptr);
	void (*glEnableVertexAttribArray)(unsigned idx);
	void (*glDrawArrays)(unsigned mode, int first, int count);

	/* Canli nesneler */
	void *gbm;
	void *gbm_surf;
	void *egl_dpy;
	void *egl_ctx;
	void *egl_surf;
	void *prev_bo;
	void *curr_bo;
	int flip_bekliyor;
	int crtc_kuruldu;
	unsigned long long flip_say;
	long long son_flip_vbl_us;	/* G161-B4: DRM page_flip olayinin cekirdek vblank zaman damgasi (us) */
	char renderer[64];

	/* GL program + dokular */
	unsigned prog_i420;
	unsigned prog_nv12;
	unsigned prog_cur;
	unsigned tex_y, tex_u, tex_v, tex_cur;
	unsigned tex_yp_sol, tex_yp_sag, tex_yp_kart;
	int tex_w, tex_h;
	enum kk_pix_fmt tex_fmt;
	unsigned long cur_nesil;
	unsigned long yp_nesil;
	unsigned long kart_nesil;
	uint32_t cur_w, cur_h;
	int video_var;
};

static void kk_gpu_bo_destroy_cb(void *bo, void *data)
{
	struct kk_gpu_bo_fb *bf = (struct kk_gpu_bo_fb *)data;
	(void)bo;
	if (bf) {
		if (bf->fb_id && bf->drm_fd >= 0)
			ioctl(bf->drm_fd, DRM_IOCTL_MODE_RMFB, &bf->fb_id);
		free(bf);
	}
}

static inline uint32_t kk_gpu_bo_fb_al(struct kk_gpu_sunum *g, void *bo)
{
	struct kk_gpu_bo_fb *bf = (struct kk_gpu_bo_fb *)g->gbm_bo_get_user_data(bo);
	if (bf)
		return bf->fb_id;

	struct drm_mode_fb_cmd2 fb2;
	memset(&fb2, 0, sizeof(fb2));
	fb2.width = g->gbm_bo_get_width(bo);
	fb2.height = g->gbm_bo_get_height(bo);
	fb2.pixel_format = KK_GBM_FMT_XRGB8888;
	fb2.handles[0] = g->gbm_bo_get_handle(bo).u32;
	fb2.pitches[0] = g->gbm_bo_get_stride(bo);
	if (ioctl(g->drm_fd, DRM_IOCTL_MODE_ADDFB2, &fb2) < 0)
		return 0;

	bf = (struct kk_gpu_bo_fb *)calloc(1, sizeof(*bf));
	if (!bf) {
		ioctl(g->drm_fd, DRM_IOCTL_MODE_RMFB, &fb2.fb_id);
		return 0;
	}
	bf->drm_fd = g->drm_fd;
	bf->fb_id = fb2.fb_id;
	g->gbm_bo_set_user_data(bo, bf, kk_gpu_bo_destroy_cb);
	return bf->fb_id;
}

static inline void kk_gpu_flip_bekle(struct kk_gpu_sunum *g, unsigned long long *vbl_us)
{
	if (!g || !g->flip_bekliyor)
		return;
	struct timespec t0, t1;
	if (vbl_us) clock_gettime(CLOCK_MONOTONIC, &t0);
	struct pollfd pfd = { .fd = g->drm_fd, .events = POLLIN };
	unsigned char buf[256];
	if (poll(&pfd, 1, 100) > 0 && (pfd.revents & POLLIN)) {
		ssize_t n = read(g->drm_fd, buf, sizeof(buf));
		ssize_t off = 0;
		while (n > 0 && off + (ssize_t)sizeof(struct drm_event) <= n) {
			struct drm_event *ev = (struct drm_event *)(buf + off);
			if (ev->length < sizeof(struct drm_event) || off + (ssize_t)ev->length > n)
				break;
			if (ev->type == DRM_EVENT_FLIP_COMPLETE &&
			    ev->length >= sizeof(struct drm_event_vblank)) {
				struct drm_event_vblank *vev = (struct drm_event_vblank *)ev;
				g->son_flip_vbl_us = (long long)vev->tv_sec * 1000000LL +
						     (long long)vev->tv_usec;
			}
			off += (ssize_t)ev->length;
		}
	}
	if (vbl_us) {
		clock_gettime(CLOCK_MONOTONIC, &t1);
		long long du = (long long)(t1.tv_sec - t0.tv_sec) * 1000000LL +
			       (long long)(t1.tv_nsec - t0.tv_nsec) / 1000LL;
		if (du > 0) *vbl_us += (unsigned long long)du;
	}
	if (g->prev_bo) {
		g->gbm_surface_release_buffer(g->gbm_surf, g->prev_bo);
		g->prev_bo = NULL;
	}
	g->flip_bekliyor = 0;
}

static inline unsigned kk_gpu_prog_derle(struct kk_gpu_sunum *g, const char *vs_src, const char *fs_src)
{
	unsigned vs = g->glCreateShader(KK_GL_VERTEX_SHADER);
	unsigned fs = g->glCreateShader(KK_GL_FRAGMENT_SHADER);
	int ok = 0;

	g->glShaderSource(vs, 1, &vs_src, NULL);
	g->glCompileShader(vs);
	g->glGetShaderiv(vs, KK_GL_COMPILE_STATUS, &ok);
	if (!ok) { g->glDeleteShader(vs); g->glDeleteShader(fs); return 0; }

	g->glShaderSource(fs, 1, &fs_src, NULL);
	g->glCompileShader(fs);
	g->glGetShaderiv(fs, KK_GL_COMPILE_STATUS, &ok);
	if (!ok) { g->glDeleteShader(vs); g->glDeleteShader(fs); return 0; }

	unsigned pr = g->glCreateProgram();
	g->glAttachShader(pr, vs);
	g->glAttachShader(pr, fs);
	g->glBindAttribLocation(pr, 0, "aPos");
	g->glBindAttribLocation(pr, 1, "aUV");
	g->glLinkProgram(pr);
	g->glGetProgramiv(pr, KK_GL_LINK_STATUS, &ok);
	g->glDeleteShader(vs);
	g->glDeleteShader(fs);
	if (!ok) { g->glDeleteProgram(pr); return 0; }
	return pr;
}

static inline void kk_gpu_orig_geri(struct kk_gpu_sunum *g)
{
	if (!g || g->drm_fd < 0)
		return;
	kk_gpu_flip_bekle(g, NULL);
	if (g->crtc_kuruldu && g->orig_fb_id) {
		struct drm_mode_crtc_page_flip pf;
		memset(&pf, 0, sizeof(pf));
		pf.crtc_id = g->crtc_id;
		pf.fb_id = g->orig_fb_id;
		pf.flags = DRM_MODE_PAGE_FLIP_EVENT;
		if (ioctl(g->drm_fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf) == 0) {
			g->flip_bekliyor = 1;
			kk_gpu_flip_bekle(g, NULL);
		} else {
			struct drm_mode_crtc crtc;
			memset(&crtc, 0, sizeof(crtc));
			crtc.crtc_id = g->crtc_id;
			if (ioctl(g->drm_fd, DRM_IOCTL_MODE_GETCRTC, &crtc) == 0) {
				struct drm_mode_card_res res;
				uint32_t conns[8];
				memset(&res, 0, sizeof(res));
				res.connector_id_ptr = (uint64_t)(uintptr_t)conns;
				res.count_connectors = 8;
				if (ioctl(g->drm_fd, DRM_IOCTL_MODE_GETRESOURCES, &res) == 0 && res.count_connectors > 0) {
					crtc.fb_id = g->orig_fb_id;
					crtc.set_connectors_ptr = (uint64_t)(uintptr_t)&conns[0];
					crtc.count_connectors = 1;
					(void)ioctl(g->drm_fd, DRM_IOCTL_MODE_SETCRTC, &crtc);
				}
			}
		}
		g->crtc_kuruldu = 0;
	}
	g->video_var = 0;
	if (g->curr_bo && g->gbm_surf) {
		g->gbm_surface_release_buffer(g->gbm_surf, g->curr_bo);
		g->curr_bo = NULL;
	}
}

static inline void kk_gpu_kapat(struct kk_gpu_sunum *g)
{
	if (!g)
		return;
	kk_gpu_orig_geri(g);
	if (g->egl_dpy && g->eglMakeCurrent) {
		if (g->egl_ctx) {
			if (g->tex_y) g->glDeleteTextures(1, &g->tex_y);
			if (g->tex_u) g->glDeleteTextures(1, &g->tex_u);
			if (g->tex_v) g->glDeleteTextures(1, &g->tex_v);
			if (g->tex_cur) g->glDeleteTextures(1, &g->tex_cur);
			if (g->tex_yp_sol) g->glDeleteTextures(1, &g->tex_yp_sol);
			if (g->tex_yp_sag) g->glDeleteTextures(1, &g->tex_yp_sag);
			if (g->tex_yp_kart) g->glDeleteTextures(1, &g->tex_yp_kart);
			if (g->prog_i420) g->glDeleteProgram(g->prog_i420);
			if (g->prog_nv12) g->glDeleteProgram(g->prog_nv12);
			if (g->prog_cur) g->glDeleteProgram(g->prog_cur);
		}
		g->eglMakeCurrent(g->egl_dpy, KK_EGL_NO_SURFACE, KK_EGL_NO_SURFACE, KK_EGL_NO_CONTEXT);
		if (g->egl_surf) g->eglDestroySurface(g->egl_dpy, g->egl_surf);
		if (g->egl_ctx) g->eglDestroyContext(g->egl_dpy, g->egl_ctx);
		g->eglTerminate(g->egl_dpy);
	}
	if (g->gbm_surf) g->gbm_surface_destroy(g->gbm_surf);
	if (g->gbm) g->gbm_device_destroy(g->gbm);
	if (g->drm_fd >= 0) close(g->drm_fd);
	if (g->dl_gl) dlclose(g->dl_gl);
	if (g->dl_egl) dlclose(g->dl_egl);
	if (g->dl_gbm) dlclose(g->dl_gbm);
	memset(g, 0, sizeof(*g));
	g->drm_fd = -1;
}

static inline int kk_gpu_ac(struct kk_gpu_sunum *g, int yatay, enum kk_olcek_kip olcek)
{
	const char *adim = "env";
	memset(g, 0, sizeof(*g));
	g->drm_fd = -1;
	g->yatay = (yatay == 2) ? 2 : (yatay ? 1 : 0);
	g->son_yatay = -1;
	g->olcek = olcek;

	if (getenv("KK_FB_SINAMA") || getenv("KK_FB"))
		return -1;

	adim = "dlopen";
	g->dl_gbm = dlopen("libgbm.so.1", RTLD_LAZY | RTLD_LOCAL);
	g->dl_egl = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
	g->dl_gl  = dlopen("libGLESv2.so.2", RTLD_LAZY | RTLD_LOCAL);
	if (!g->dl_gbm || !g->dl_egl || !g->dl_gl) {
		fprintf(stderr, "kk-gpu: dlopen hata (%s)\n", dlerror() ? dlerror() : "-");
		goto hata;
	}
	adim = "dlsym";

#define KK_SYM(lib, f) do { *(void **)(&g->f) = dlsym(g->lib, #f); if (!g->f) goto hata; } while (0)
	KK_SYM(dl_gbm, gbm_create_device);
	KK_SYM(dl_gbm, gbm_device_destroy);
	KK_SYM(dl_gbm, gbm_surface_create);
	KK_SYM(dl_gbm, gbm_surface_destroy);
	KK_SYM(dl_gbm, gbm_surface_lock_front_buffer);
	KK_SYM(dl_gbm, gbm_surface_release_buffer);
	KK_SYM(dl_gbm, gbm_bo_get_width);
	KK_SYM(dl_gbm, gbm_bo_get_height);
	KK_SYM(dl_gbm, gbm_bo_get_stride);
	KK_SYM(dl_gbm, gbm_bo_get_handle);
	KK_SYM(dl_gbm, gbm_bo_get_user_data);
	KK_SYM(dl_gbm, gbm_bo_set_user_data);

	KK_SYM(dl_egl, eglGetProcAddress);
	KK_SYM(dl_egl, eglGetDisplay);
	KK_SYM(dl_egl, eglInitialize);
	KK_SYM(dl_egl, eglTerminate);
	KK_SYM(dl_egl, eglBindAPI);
	KK_SYM(dl_egl, eglChooseConfig);
	KK_SYM(dl_egl, eglGetConfigAttrib);
	KK_SYM(dl_egl, eglCreateContext);
	KK_SYM(dl_egl, eglDestroyContext);
	KK_SYM(dl_egl, eglCreateWindowSurface);
	KK_SYM(dl_egl, eglDestroySurface);
	KK_SYM(dl_egl, eglMakeCurrent);
	KK_SYM(dl_egl, eglSwapBuffers);
	*(void **)(&g->eglSwapInterval) = dlsym(g->dl_egl, "eglSwapInterval");
	*(void **)(&g->eglGetPlatformDisplay) = g->eglGetProcAddress("eglGetPlatformDisplayEXT");

	KK_SYM(dl_gl, glGetString);
	KK_SYM(dl_gl, glViewport);
	KK_SYM(dl_gl, glClearColor);
	KK_SYM(dl_gl, glClear);
	KK_SYM(dl_gl, glEnable);
	KK_SYM(dl_gl, glDisable);
	KK_SYM(dl_gl, glBlendFunc);
	KK_SYM(dl_gl, glPixelStorei);
	KK_SYM(dl_gl, glGenTextures);
	KK_SYM(dl_gl, glDeleteTextures);
	KK_SYM(dl_gl, glActiveTexture);
	KK_SYM(dl_gl, glBindTexture);
	KK_SYM(dl_gl, glTexParameteri);
	KK_SYM(dl_gl, glTexImage2D);
	KK_SYM(dl_gl, glTexSubImage2D);
	KK_SYM(dl_gl, glCreateShader);
	KK_SYM(dl_gl, glShaderSource);
	KK_SYM(dl_gl, glCompileShader);
	KK_SYM(dl_gl, glGetShaderiv);
	KK_SYM(dl_gl, glDeleteShader);
	KK_SYM(dl_gl, glCreateProgram);
	KK_SYM(dl_gl, glAttachShader);
	KK_SYM(dl_gl, glBindAttribLocation);
	KK_SYM(dl_gl, glLinkProgram);
	KK_SYM(dl_gl, glGetProgramiv);
	KK_SYM(dl_gl, glDeleteProgram);
	KK_SYM(dl_gl, glUseProgram);
	KK_SYM(dl_gl, glGetUniformLocation);
	KK_SYM(dl_gl, glUniform1i);
	KK_SYM(dl_gl, glVertexAttribPointer);
	KK_SYM(dl_gl, glEnableVertexAttribArray);
	KK_SYM(dl_gl, glDrawArrays);
#undef KK_SYM

	adim = "drm_open";
	const char *dyol = getenv("KK_DRM");
	if (!dyol || !dyol[0]) dyol = "/dev/dri/card0";
	g->drm_fd = open(dyol, O_RDWR | O_CLOEXEC);
	if (g->drm_fd < 0)
		goto hata;

	adim = "drm_res";
	struct drm_mode_card_res res;
	uint32_t fbs[8], crtcs[8], conns[8], encs[8];
	memset(&res, 0, sizeof(res));
	res.fb_id_ptr = (uint64_t)(uintptr_t)fbs; res.count_fbs = 8;
	res.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs; res.count_crtcs = 8;
	res.connector_id_ptr = (uint64_t)(uintptr_t)conns; res.count_connectors = 8;
	res.encoder_id_ptr = (uint64_t)(uintptr_t)encs; res.count_encoders = 8;
	if (ioctl(g->drm_fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0 || res.count_crtcs == 0)
		goto hata;

	adim = "drm_crtc";
	struct drm_mode_crtc crtc;
	memset(&crtc, 0, sizeof(crtc));
	crtc.crtc_id = crtcs[0];
	if (ioctl(g->drm_fd, DRM_IOCTL_MODE_GETCRTC, &crtc) < 0 || !crtc.fb_id ||
	    !crtc.mode.hdisplay || !crtc.mode.vdisplay)
		goto hata;

	g->crtc_id = crtc.crtc_id;
	g->orig_fb_id = crtc.fb_id;
	g->w = crtc.mode.hdisplay;
	g->h = crtc.mode.vdisplay;

	adim = "gbm_dev";
	g->gbm = g->gbm_create_device(g->drm_fd);
	if (!g->gbm) goto hata;
	adim = "gbm_surf";
	g->gbm_surf = g->gbm_surface_create(g->gbm, g->w, g->h, KK_GBM_FMT_XRGB8888,
					    KK_GBM_USE_SCANOUT | KK_GBM_USE_RENDERING);
	if (!g->gbm_surf) goto hata;

	adim = "egl_dpy";
	if (g->eglGetPlatformDisplay)
		g->egl_dpy = g->eglGetPlatformDisplay(KK_EGL_PLATFORM_GBM_KHR, g->gbm, NULL);
	if (g->egl_dpy == KK_EGL_NO_DISPLAY)
		g->egl_dpy = g->eglGetDisplay(g->gbm);
	if (g->egl_dpy == KK_EGL_NO_DISPLAY) goto hata;

	adim = "egl_init";
	int maj = 0, min = 0;
	if (!g->eglInitialize(g->egl_dpy, &maj, &min)) goto hata;
	if (!g->eglBindAPI(KK_EGL_OPENGL_ES_API)) goto hata;

	adim = "egl_cfg";
	static const int cfg_attr[] = {
		KK_EGL_SURFACE_TYPE, KK_EGL_WINDOW_BIT,
		KK_EGL_RED_SIZE, 8,
		KK_EGL_GREEN_SIZE, 8,
		KK_EGL_BLUE_SIZE, 8,
		KK_EGL_RENDERABLE_TYPE, KK_EGL_OPENGL_ES2_BIT,
		KK_EGL_NONE
	};
	void *cfgs[64];
	void *cfg = NULL;
	int ncfg = 0;
	if (!g->eglChooseConfig(g->egl_dpy, cfg_attr, cfgs, 64, &ncfg) || ncfg < 1)
		goto hata;
	for (int ci = 0; ci < ncfg; ci++) {
		int vid = 0;
		if (g->eglGetConfigAttrib(g->egl_dpy, cfgs[ci], KK_EGL_NATIVE_VISUAL_ID, &vid) &&
		    (uint32_t)vid == KK_GBM_FMT_XRGB8888) {
			cfg = cfgs[ci];
			break;
		}
	}
	if (!cfg)
		cfg = cfgs[0];

	adim = "egl_ctx";
	static const int ctx_attr[] = { KK_EGL_CONTEXT_CLIENT_V, 2, KK_EGL_NONE };
	g->egl_ctx = g->eglCreateContext(g->egl_dpy, cfg, KK_EGL_NO_CONTEXT, ctx_attr);
	if (!g->egl_ctx) goto hata;
	adim = "egl_surf";
	g->egl_surf = g->eglCreateWindowSurface(g->egl_dpy, cfg, g->gbm_surf, NULL);
	if (!g->egl_surf) goto hata;
	adim = "egl_cur";
	if (!g->eglMakeCurrent(g->egl_dpy, g->egl_surf, g->egl_surf, g->egl_ctx))
		goto hata;
	if (g->eglSwapInterval)
		g->eglSwapInterval(g->egl_dpy, 0); /* vsync DRM page_flip ile yonetilir */

	adim = "renderer";
	const unsigned char *ren = g->glGetString(KK_GL_RENDERER);
	snprintf(g->renderer, sizeof(g->renderer), "%s", ren ? (const char *)ren : "bilinmeyen");
	/* Yazilim rastlayiciya (llvmpipe/softpipe) dusmektense CPU DRM yoluna don */
	if (strstr(g->renderer, "llvmpipe") || strstr(g->renderer, "softpipe") || strstr(g->renderer, "swrast")) {
		fprintf(stderr, "kk-gpu: yazilim renderer (%s)\n", g->renderer);
		goto hata;
	}
	adim = "shader";

	static const char *vs_src =
		"attribute vec2 aPos;\n"
		"attribute vec2 aUV;\n"
		"varying vec2 vUV;\n"
		"void main() { gl_Position = vec4(aPos, 0.0, 1.0); vUV = aUV; }\n";
	static const char *fs_i420 =
		"precision mediump float;\n"
		"varying vec2 vUV;\n"
		"uniform sampler2D uY, uU, uV;\n"
		"void main() {\n"
		"  float y = texture2D(uY, vUV).r * 1.16438356 - 0.07305936;\n"
		"  float u = texture2D(uU, vUV).r - 0.50196078;\n"
		"  float v = texture2D(uV, vUV).r - 0.50196078;\n"
		"  vec3 rgb = vec3(y + 1.792741*v, y - 0.213249*u - 0.532909*v, y + 2.112402*u);\n"
		"  gl_FragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);\n"
		"}\n";
	static const char *fs_nv12 =
		"precision mediump float;\n"
		"varying vec2 vUV;\n"
		"uniform sampler2D uY, uUV;\n"
		"void main() {\n"
		"  float y = texture2D(uY, vUV).r * 1.16438356 - 0.07305936;\n"
		"  vec4 uv = texture2D(uUV, vUV);\n"
		"  float u = uv.r - 0.50196078;\n"
		"  float v = uv.a - 0.50196078;\n"
		"  vec3 rgb = vec3(y + 1.792741*v, y - 0.213249*u - 0.532909*v, y + 2.112402*u);\n"
		"  gl_FragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);\n"
		"}\n";
	static const char *fs_cur =
		"precision mediump float;\n"
		"varying vec2 vUV;\n"
		"uniform sampler2D uCur;\n"
		"void main() {\n"
		"  vec4 c = texture2D(uCur, vUV);\n"
		"  gl_FragColor = vec4(c.b, c.g, c.r, c.a);\n" /* ARGB LE (B,G,R,A) -> RGBA */
		"}\n";

	g->prog_i420 = kk_gpu_prog_derle(g, vs_src, fs_i420);
	g->prog_nv12 = kk_gpu_prog_derle(g, vs_src, fs_nv12);
	g->prog_cur  = kk_gpu_prog_derle(g, vs_src, fs_cur);
	if (!g->prog_i420 || !g->prog_nv12 || !g->prog_cur)
		goto hata;

	g->glUseProgram(g->prog_i420);
	g->glUniform1i(g->glGetUniformLocation(g->prog_i420, "uY"), 0);
	g->glUniform1i(g->glGetUniformLocation(g->prog_i420, "uU"), 1);
	g->glUniform1i(g->glGetUniformLocation(g->prog_i420, "uV"), 2);
	g->glUseProgram(g->prog_nv12);
	g->glUniform1i(g->glGetUniformLocation(g->prog_nv12, "uY"), 0);
	g->glUniform1i(g->glGetUniformLocation(g->prog_nv12, "uUV"), 1);
	g->glUseProgram(g->prog_cur);
	g->glUniform1i(g->glGetUniformLocation(g->prog_cur, "uCur"), 0);

	unsigned t[7] = { 0, 0, 0, 0, 0, 0, 0 };
	g->glGenTextures(7, t);
	g->tex_y = t[0]; g->tex_u = t[1]; g->tex_v = t[2]; g->tex_cur = t[3];
	g->tex_yp_sol = t[4]; g->tex_yp_sag = t[5]; g->tex_yp_kart = t[6];
	for (int i = 0; i < 7; i++) {
		g->glBindTexture(KK_GL_TEXTURE_2D, t[i]);
		g->glTexParameteri(KK_GL_TEXTURE_2D, KK_GL_TEXTURE_MIN_FILT, KK_GL_LINEAR);
		g->glTexParameteri(KK_GL_TEXTURE_2D, KK_GL_TEXTURE_MAG_FILT, KK_GL_LINEAR);
		g->glTexParameteri(KK_GL_TEXTURE_2D, KK_GL_TEXTURE_WRAP_S, KK_GL_CLAMP_TO_EDGE);
		g->glTexParameteri(KK_GL_TEXTURE_2D, KK_GL_TEXTURE_WRAP_T, KK_GL_CLAMP_TO_EDGE);
	}
	g->glPixelStorei(KK_GL_UNPACK_ALIGN, 1);
	g->glViewport(0, 0, (int)g->w, (int)g->h);
	g->glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	/* Ana is parcacigindan birak; sunum_dongu kendi is parcaciginda kk_gpu_bagla(g, 1) ile alir */
	g->eglMakeCurrent(g->egl_dpy, KK_EGL_NO_SURFACE, KK_EGL_NO_SURFACE, KK_EGL_NO_CONTEXT);
	g->aktif = 1;
	return 0;

hata:
	fprintf(stderr, "kk-gpu: acilis basarisiz (adim=%s errno=%d)\n", adim, errno);
	kk_gpu_kapat(g);
	return -1;
}

static inline int kk_gpu_bagla(struct kk_gpu_sunum *g, int al)
{
	if (!g || !g->aktif || !g->egl_dpy)
		return -1;
	if (al)
		return g->eglMakeCurrent(g->egl_dpy, g->egl_surf, g->egl_surf, g->egl_ctx) ? 0 : -1;
	return g->eglMakeCurrent(g->egl_dpy, KK_EGL_NO_SURFACE, KK_EGL_NO_SURFACE, KK_EGL_NO_CONTEXT) ? 0 : -1;
}

static inline void kk_gpu_geometri_kur(struct kk_gpu_sunum *g, int sw, int sh)
{
	uint32_t rw = g->yatay ? (uint32_t)sh : (uint32_t)sw;
	uint32_t rh = g->yatay ? (uint32_t)sw : (uint32_t)sh;
	uint32_t src_x0 = 0, src_y0 = 0, src_cw = (uint32_t)sw, src_ch = (uint32_t)sh;

	if (g->olcek == KK_OLCEK_UZAT) {
		g->out_w = g->w;
		g->out_h = g->h;
	} else if (g->olcek == KK_OLCEK_PANEL) {
		g->out_w = g->w;
		g->out_h = g->h;
		if (g->panel.kurulu && g->panel.aktif_ch > 0 &&
		    g->panel.aktif_y0 + g->panel.aktif_ch <= (uint32_t)sh) {
			src_y0 = g->panel.aktif_y0;
			src_ch = g->panel.aktif_ch;
		}
	} else if (g->olcek == KK_OLCEK_DOLDUR) {
		g->out_w = g->w;
		g->out_h = g->h;
		if ((uint64_t)g->w * rh < (uint64_t)g->h * rw) {
			uint32_t yrw = (uint32_t)(((uint64_t)g->w * rh + g->h / 2u) / g->h);
			if (yrw < 1u) yrw = 1u;
			if (yrw > rw) yrw = rw;
			if (g->yatay) { src_ch = yrw; src_y0 = ((uint32_t)sh - src_ch) / 2u; }
			else { src_cw = yrw; src_x0 = ((uint32_t)sw - src_cw) / 2u; }
		} else if ((uint64_t)g->w * rh > (uint64_t)g->h * rw) {
			uint32_t yrh = (uint32_t)(((uint64_t)g->h * rw + g->w / 2u) / g->w);
			if (yrh < 1u) yrh = 1u;
			if (yrh > rh) yrh = rh;
			if (g->yatay) { src_cw = yrh; src_x0 = ((uint32_t)sw - src_cw) / 2u; }
			else { src_ch = yrh; src_y0 = ((uint32_t)sh - src_ch) / 2u; }
		}
	} else {
		if ((uint64_t)g->w * rh <= (uint64_t)g->h * rw) {
			g->out_w = g->w;
			g->out_h = (uint32_t)(((uint64_t)g->w * rh) / rw);
		} else {
			g->out_h = g->h;
			g->out_w = (uint32_t)(((uint64_t)g->h * rw) / rh);
		}
	}
	if (!g->out_w) g->out_w = 1;
	if (!g->out_h) g->out_h = 1;
	g->ox = (g->w - g->out_w) / 2u;
	g->oy = (g->h - g->out_h) / 2u;
	g->src_x0 = src_x0; g->src_y0 = src_y0;
	g->src_cw = src_cw; g->src_ch = src_ch;
	g->son_sw = sw; g->son_sh = sh;
	g->son_yatay = g->yatay;
	g->son_olcek = g->olcek;
}

static inline void kk_gpu_sunum_bitir(struct kk_gpu_sunum *g, unsigned long long *vbl_us)
{
	g->eglSwapBuffers(g->egl_dpy, g->egl_surf);
	void *bo = g->gbm_surface_lock_front_buffer(g->gbm_surf);
	if (!bo)
		return;
	uint32_t fb_id = kk_gpu_bo_fb_al(g, bo);
	if (!fb_id) {
		g->gbm_surface_release_buffer(g->gbm_surf, bo);
		return;
	}
	/* Onceki flip tamamlanmadan yenisini gonderme (yirtilmasiz 60 Hz) */
	kk_gpu_flip_bekle(g, vbl_us);

	struct drm_mode_crtc_page_flip pf;
	memset(&pf, 0, sizeof(pf));
	pf.crtc_id = g->crtc_id;
	pf.fb_id = fb_id;
	pf.flags = DRM_MODE_PAGE_FLIP_EVENT;
	if (ioctl(g->drm_fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf) == 0) {
		g->prev_bo = g->curr_bo;
		g->curr_bo = bo;
		g->flip_bekliyor = 1;
		g->crtc_kuruldu = 1;
		g->flip_say++;
	} else {
		g->gbm_surface_release_buffer(g->gbm_surf, bo);
	}
}

static inline void kk_gpu_yp_dortgen(struct kk_gpu_sunum *g, unsigned tex,
				     float ex0, float ey0, float ex1, float ey1, int yatay)
{
	float p[8] = {
		2.0f * ex0 / (float)g->w - 1.0f, 1.0f - 2.0f * ey0 / (float)g->h,
		2.0f * ex1 / (float)g->w - 1.0f, 1.0f - 2.0f * ey0 / (float)g->h,
		2.0f * ex0 / (float)g->w - 1.0f, 1.0f - 2.0f * ey1 / (float)g->h,
		2.0f * ex1 / (float)g->w - 1.0f, 1.0f - 2.0f * ey1 / (float)g->h
	};
	float uv[8];
	if (yatay == 1) {
		/* 90° CW: uy=0 (ust) -> ex1, uy=1 (alt) -> ex0; ux=0 (sol) -> ey0, ux=1 (sag) -> ey1 */
		uv[0] = 0.0f; uv[1] = 1.0f;
		uv[2] = 0.0f; uv[3] = 0.0f;
		uv[4] = 1.0f; uv[5] = 1.0f;
		uv[6] = 1.0f; uv[7] = 0.0f;
	} else {
		/* 270° CW: uy=0 (ust) -> ex0, uy=1 (alt) -> ex1; ux=0 (sol) -> ey1, ux=1 (sag) -> ey0 */
		uv[0] = 1.0f; uv[1] = 0.0f;
		uv[2] = 1.0f; uv[3] = 1.0f;
		uv[4] = 0.0f; uv[5] = 0.0f;
		uv[6] = 0.0f; uv[7] = 1.0f;
	}
	g->glUseProgram(g->prog_cur);
	g->glActiveTexture(KK_GL_TEXTURE0);
	g->glBindTexture(KK_GL_TEXTURE_2D, tex);
	g->glVertexAttribPointer(0, 2, KK_GL_FLOAT, 0, 0, p);
	g->glVertexAttribPointer(1, 2, KK_GL_FLOAT, 0, 0, uv);
	g->glDrawArrays(KK_GL_TRIANGLE_STRIP, 0, 4);
}

static inline void kk_gpu_sahne_ciz_yp(struct kk_gpu_sunum *g, const struct kk_imlec_goruntu *im,
				       const struct kk_yp_durum *yp, unsigned long long *vbl_us)
{
	if (!g || !g->aktif || !g->video_var || g->son_sw <= 0 || g->son_sh <= 0)
		return;

	float xL = 2.0f * (float)g->ox / (float)g->w - 1.0f;
	float xR = 2.0f * (float)(g->ox + g->out_w) / (float)g->w - 1.0f;
	float yT = 1.0f - 2.0f * (float)g->oy / (float)g->h;
	float yB = 1.0f - 2.0f * (float)(g->oy + g->out_h) / (float)g->h;

	float u0 = (float)g->src_x0 / (float)g->son_sw;
	float u1 = (float)(g->src_x0 + g->src_cw) / (float)g->son_sw;
	float v0 = (float)g->src_y0 / (float)g->son_sh;
	float v1 = (float)(g->src_y0 + g->src_ch) / (float)g->son_sh;

	float pos[8] = { xL, yT,  xR, yT,  xL, yB,  xR, yB };
	float uv[8];
	if (g->yatay == 1) {
		/* 90° CW (kablo sagda / dikeye cevrilmis monitor): ust->alt = u0->u1, sol->sag = v1->v0 */
		uv[0] = u0; uv[1] = v1;
		uv[2] = u0; uv[3] = v0;
		uv[4] = u1; uv[5] = v1;
		uv[6] = u1; uv[7] = v0;
	} else if (g->yatay == 2) {
		/* 270° CW / 90° CCW (kablo solda): ust->alt = u1->u0, sol->sag = v0->v1 */
		uv[0] = u1; uv[1] = v0;
		uv[2] = u1; uv[3] = v1;
		uv[4] = u0; uv[5] = v0;
		uv[6] = u0; uv[7] = v1;
	} else {
		uv[0] = u0; uv[1] = v0;
		uv[2] = u1; uv[3] = v0;
		uv[4] = u0; uv[5] = v1;
		uv[6] = u1; uv[7] = v1;
	}

	g->glDisable(KK_GL_BLEND);
	g->glClear(KK_GL_COLOR_BUFFER_BIT);
	if (g->son_fmt == KK_FMT_I420) {
		g->glUseProgram(g->prog_i420);
		g->glActiveTexture(KK_GL_TEXTURE0); g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_y);
		g->glActiveTexture(KK_GL_TEXTURE1); g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_u);
		g->glActiveTexture(KK_GL_TEXTURE2); g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_v);
	} else {
		g->glUseProgram(g->prog_nv12);
		g->glActiveTexture(KK_GL_TEXTURE0); g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_y);
		g->glActiveTexture(KK_GL_TEXTURE1); g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_u);
	}
	g->glVertexAttribPointer(0, 2, KK_GL_FLOAT, 0, 0, pos);
	g->glEnableVertexAttribArray(0);
	g->glVertexAttribPointer(1, 2, KK_GL_FLOAT, 0, 0, uv);
	g->glEnableVertexAttribArray(1);
	g->glDrawArrays(KK_GL_TRIANGLE_STRIP, 0, 4);

	/* B3 donanim imleci (GPU alpha-blend, 0 CPU piksel dongusu) */
	if (im && im->gorunur && im->w && im->h && g->src_cw && g->src_ch) {
		if (im->surum != g->cur_nesil || im->w != g->cur_w || im->h != g->cur_h) {
			g->glActiveTexture(KK_GL_TEXTURE0);
			g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_cur);
			g->glPixelStorei(KK_GL_UNPACK_ROW_LEN, 0);
			g->glTexImage2D(KK_GL_TEXTURE_2D, 0, KK_GL_RGBA, (int)im->w, (int)im->h, 0,
					KK_GL_RGBA, KK_GL_UNSIGNED_BYTE, im->piksel);
			g->cur_nesil = im->surum;
			g->cur_w = im->w;
			g->cur_h = im->h;
		}
		float cx0 = (float)g->src_x0, cy0 = (float)g->src_y0;
		float cw = (float)g->src_cw, ch = (float)g->src_ch;
		float sx0 = (float)im->x, sy0 = (float)im->y;
		float sx1 = sx0 + (float)im->w, sy1 = sy0 + (float)im->h;
		float ex0, ex1, ey0, ey1;
		float cuv[8];
		if (g->yatay == 1) {
			ey0 = (float)g->oy + ((sx0 - cx0) / cw) * (float)g->out_h;
			ey1 = (float)g->oy + ((sx1 - cx0) / cw) * (float)g->out_h;
			ex0 = (float)g->ox + (((cy0 + ch) - sy1) / ch) * (float)g->out_w;
			ex1 = (float)g->ox + (((cy0 + ch) - sy0) / ch) * (float)g->out_w;
			cuv[0] = 0.0f; cuv[1] = 1.0f;
			cuv[2] = 0.0f; cuv[3] = 0.0f;
			cuv[4] = 1.0f; cuv[5] = 1.0f;
			cuv[6] = 1.0f; cuv[7] = 0.0f;
		} else if (g->yatay == 2) {
			ey0 = (float)g->oy + (((cx0 + cw) - sx1) / cw) * (float)g->out_h;
			ey1 = (float)g->oy + (((cx0 + cw) - sx0) / cw) * (float)g->out_h;
			ex0 = (float)g->ox + ((sy0 - cy0) / ch) * (float)g->out_w;
			ex1 = (float)g->ox + ((sy1 - cy0) / ch) * (float)g->out_w;
			cuv[0] = 1.0f; cuv[1] = 0.0f;
			cuv[2] = 1.0f; cuv[3] = 1.0f;
			cuv[4] = 0.0f; cuv[5] = 0.0f;
			cuv[6] = 0.0f; cuv[7] = 1.0f;
		} else {
			ex0 = (float)g->ox + ((sx0 - cx0) / cw) * (float)g->out_w;
			ex1 = (float)g->ox + ((sx1 - cx0) / cw) * (float)g->out_w;
			ey0 = (float)g->oy + ((sy0 - cy0) / ch) * (float)g->out_h;
			ey1 = (float)g->oy + ((sy1 - cy0) / ch) * (float)g->out_h;
			cuv[0] = 0.0f; cuv[1] = 0.0f;
			cuv[2] = 1.0f; cuv[3] = 0.0f;
			cuv[4] = 0.0f; cuv[5] = 1.0f;
			cuv[6] = 1.0f; cuv[7] = 1.0f;
		}
		float cpos[8] = {
			2.0f * ex0 / (float)g->w - 1.0f, 1.0f - 2.0f * ey0 / (float)g->h,
			2.0f * ex1 / (float)g->w - 1.0f, 1.0f - 2.0f * ey0 / (float)g->h,
			2.0f * ex0 / (float)g->w - 1.0f, 1.0f - 2.0f * ey1 / (float)g->h,
			2.0f * ex1 / (float)g->w - 1.0f, 1.0f - 2.0f * ey1 / (float)g->h
		};
		g->glEnable(KK_GL_BLEND);
		g->glBlendFunc(KK_GL_SRC_ALPHA, KK_GL_ONE_MINUS_SRCA);
		g->glUseProgram(g->prog_cur);
		g->glActiveTexture(KK_GL_TEXTURE0);
		g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_cur);
		g->glVertexAttribPointer(0, 2, KK_GL_FLOAT, 0, 0, cpos);
		g->glVertexAttribPointer(1, 2, KK_GL_FLOAT, 0, 0, cuv);
		g->glDrawArrays(KK_GL_TRIANGLE_STRIP, 0, 4);
		g->glDisable(KK_GL_BLEND);
	}

	/* G159-D / G164-F: Yan paneller (tam veya 5 sn gecici sag bant) + Pil/Wi-Fi kucuk karti */
	if (yp && g->yatay && (yp->gorunur || yp->sag_gorunur)) {
		if (yp->surum != g->yp_nesil) {
			g->glActiveTexture(KK_GL_TEXTURE0);
			g->glPixelStorei(KK_GL_UNPACK_ROW_LEN, 0);
			if (yp->gorunur) {
				g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_yp_sol);
				g->glTexImage2D(KK_GL_TEXTURE_2D, 0, KK_GL_RGBA, (int)KK_YP_W, (int)KK_YP_H, 0,
						KK_GL_RGBA, KK_GL_UNSIGNED_BYTE, yp->sol_px);
			}
			g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_yp_sag);
			g->glTexImage2D(KK_GL_TEXTURE_2D, 0, KK_GL_RGBA, (int)KK_YP_W, (int)KK_YP_H, 0,
					KK_GL_RGBA, KK_GL_UNSIGNED_BYTE, yp->sag_px);
			g->yp_nesil = yp->surum;
		}
		float x0 = (float)KK_YP_X0;
		float x1 = (float)(KK_YP_X0 + KK_YP_H);
		float uy0 = (float)KK_YP_UST_Y0, uy1 = (float)(KK_YP_UST_Y0 + KK_YP_W);
		float ay0 = (float)KK_YP_ALT_Y0, ay1 = (float)(KK_YP_ALT_Y0 + KK_YP_W);
		g->glDisable(KK_GL_BLEND);
		if (g->yatay == 1) {
			if (yp->gorunur && g->olcek == KK_OLCEK_SIGDIR && g->oy >= 100u)
				kk_gpu_yp_dortgen(g, g->tex_yp_sol, x0, uy0, x1, uy1, 1);
			if (yp->sag_gorunur)
				kk_gpu_yp_dortgen(g, g->tex_yp_sag, x0, ay0, x1, ay1, 1);
		} else {
			if (yp->gorunur && g->olcek == KK_OLCEK_SIGDIR && g->oy >= 100u)
				kk_gpu_yp_dortgen(g, g->tex_yp_sol, x0, ay0, x1, ay1, 2);
			if (yp->sag_gorunur)
				kk_gpu_yp_dortgen(g, g->tex_yp_sag, x0, uy0, x1, uy1, 2);
		}
		if (yp->kart_tip != KK_YP_KART_YOK && yp->gorunur) {
			if (yp->kart_surum != g->kart_nesil) {
				g->glActiveTexture(KK_GL_TEXTURE0);
				g->glPixelStorei(KK_GL_UNPACK_ROW_LEN, 0);
				g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_yp_kart);
				g->glTexImage2D(KK_GL_TEXTURE_2D, 0, KK_GL_RGBA,
						(int)KK_YP_KART_W, (int)KK_YP_KART_H, 0,
						KK_GL_RGBA, KK_GL_UNSIGNED_BYTE, yp->kart_px);
				g->kart_nesil = yp->kart_surum;
			}
			g->glEnable(KK_GL_BLEND);
			g->glBlendFunc(KK_GL_SRC_ALPHA, KK_GL_ONE_MINUS_SRCA);
			if (g->yatay == 1) {
				float kx0 = (float)(KK_YP_H - (KK_YP_KART_UY + KK_YP_KART_H));
				float kx1 = (float)(KK_YP_H - KK_YP_KART_UY);
				float ky0 = (float)KK_YP_KART_UX;
				float ky1 = (float)(KK_YP_KART_UX + KK_YP_KART_W);
				kk_gpu_yp_dortgen(g, g->tex_yp_kart, kx0, ky0, kx1, ky1, 1);
			} else {
				float kx0 = (float)KK_YP_KART_UY;
				float kx1 = (float)(KK_YP_KART_UY + KK_YP_KART_H);
				float ky0 = (float)(2312u - (KK_YP_KART_UX + KK_YP_KART_W));
				float ky1 = (float)(2312u - KK_YP_KART_UX);
				kk_gpu_yp_dortgen(g, g->tex_yp_kart, kx0, ky0, kx1, ky1, 2);
			}
			g->glDisable(KK_GL_BLEND);
		}
	}

	kk_gpu_sunum_bitir(g, vbl_us);
}

static inline void kk_gpu_sahne_ciz(struct kk_gpu_sunum *g, const struct kk_imlec_goruntu *im,
				    unsigned long long *vbl_us)
{
	kk_gpu_sahne_ciz_yp(g, im, NULL, vbl_us);
}

static inline void kk_gpu_ciz_imlecli_yp(struct kk_gpu_sunum *g, const struct kk_yuv_kare *k,
					 const struct kk_imlec_goruntu *im,
					 const struct kk_yp_durum *yp,
					 unsigned long long *vbl_us)
{
	if (!g || !g->aktif || !k || k->w <= 0 || k->h <= 0)
		return;
	int panel_deg = (g->olcek == KK_OLCEK_PANEL) ? kk_panel_serit_tara(&g->panel, k) : 0;
	if (panel_deg || k->w != g->son_sw || k->h != g->son_sh || g->olcek != g->son_olcek || g->yatay != g->son_yatay)
		kk_gpu_geometri_kur(g, k->w, k->h);

	int yeni_doku = (k->w != g->tex_w || k->h != g->tex_h || k->fmt != g->tex_fmt);
	int cw = (k->w + 1) >> 1;
	int ch = (k->h + 1) >> 1;

	/* Y duzlemi yukle */
	g->glActiveTexture(KK_GL_TEXTURE0);
	g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_y);
	g->glPixelStorei(KK_GL_UNPACK_ROW_LEN, (k->sy != k->w) ? k->sy : 0);
	if (yeni_doku)
		g->glTexImage2D(KK_GL_TEXTURE_2D, 0, KK_GL_LUMINANCE, k->w, k->h, 0,
				KK_GL_LUMINANCE, KK_GL_UNSIGNED_BYTE, k->y);
	else
		g->glTexSubImage2D(KK_GL_TEXTURE_2D, 0, 0, 0, k->w, k->h,
				   KK_GL_LUMINANCE, KK_GL_UNSIGNED_BYTE, k->y);

	if (k->fmt == KK_FMT_I420) {
		g->glActiveTexture(KK_GL_TEXTURE1);
		g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_u);
		g->glPixelStorei(KK_GL_UNPACK_ROW_LEN, (k->su != cw) ? k->su : 0);
		if (yeni_doku)
			g->glTexImage2D(KK_GL_TEXTURE_2D, 0, KK_GL_LUMINANCE, cw, ch, 0,
					KK_GL_LUMINANCE, KK_GL_UNSIGNED_BYTE, k->u);
		else
			g->glTexSubImage2D(KK_GL_TEXTURE_2D, 0, 0, 0, cw, ch,
					   KK_GL_LUMINANCE, KK_GL_UNSIGNED_BYTE, k->u);

		g->glActiveTexture(KK_GL_TEXTURE2);
		g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_v);
		g->glPixelStorei(KK_GL_UNPACK_ROW_LEN, (k->sv != cw) ? k->sv : 0);
		if (yeni_doku)
			g->glTexImage2D(KK_GL_TEXTURE_2D, 0, KK_GL_LUMINANCE, cw, ch, 0,
					KK_GL_LUMINANCE, KK_GL_UNSIGNED_BYTE, k->v);
		else
			g->glTexSubImage2D(KK_GL_TEXTURE_2D, 0, 0, 0, cw, ch,
					   KK_GL_LUMINANCE, KK_GL_UNSIGNED_BYTE, k->v);
	} else {
		g->glActiveTexture(KK_GL_TEXTURE1);
		g->glBindTexture(KK_GL_TEXTURE_2D, g->tex_u);
		g->glPixelStorei(KK_GL_UNPACK_ROW_LEN, (k->su != cw * 2) ? (k->su / 2) : 0);
		if (yeni_doku)
			g->glTexImage2D(KK_GL_TEXTURE_2D, 0, KK_GL_LUMINANCE_ALPHA, cw, ch, 0,
					KK_GL_LUMINANCE_ALPHA, KK_GL_UNSIGNED_BYTE, k->u);
		else
			g->glTexSubImage2D(KK_GL_TEXTURE_2D, 0, 0, 0, cw, ch,
					   KK_GL_LUMINANCE_ALPHA, KK_GL_UNSIGNED_BYTE, k->u);
	}
	g->glPixelStorei(KK_GL_UNPACK_ROW_LEN, 0);
	g->tex_w = k->w;
	g->tex_h = k->h;
	g->tex_fmt = k->fmt;
	g->son_fmt = k->fmt;
	g->video_var = 1;

	kk_gpu_sahne_ciz_yp(g, im, yp, vbl_us);
}

static inline void kk_gpu_ciz_imlecli(struct kk_gpu_sunum *g, const struct kk_yuv_kare *k,
				      const struct kk_imlec_goruntu *im,
				      unsigned long long *vbl_us)
{
	kk_gpu_ciz_imlecli_yp(g, k, im, NULL, vbl_us);
}

#endif /* KK_GPU_SUNUM_H */
