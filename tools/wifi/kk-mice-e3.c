/* kk-mice-e3 (G150): MS-MICE E2+E3 tam kablosuz ekran alicisi.
 * - mDNS duyuru/yanit (yalniz kendi adimiz), MS-MICE TCP 7250, RTSP M1-M7/M13/M16/M8.
 * - RTP/MPEG-TS -> H.264 CPU cozme -> DRM 3-tamponlu vsync PAGE_FLIP (/dev/fb0 yedekli).
 * - G150 ayri bayrakli iyilestirmeler:
 *     * B1 (--pref-mod, --edid-oran akici|keskin|panel|16x9): preferred-display-mode-supported=1 + EDID yerli oran.
 *     * B2 (--bicim-degis): microsoft_format_change_capability + oturum ici M4/PAUSE yeniden kurulum.
 *     * B3 (--imlec [--imlec-port 19002]): [MS-WDHCE] donanim imleci (UDP+RTP, PNG, 60 Hz flip).
 *     * B4 (--idr): wfd_idr_request_capability=1 + kayipta/hatada M13 wfd_idr_request (<= 1/sn).
 *     * B5 (--edid-olcek [--edid-olcek-ppi 190]): EDID fiziksel boyut (~190 ppi -> Windows ~%200 olcek).
 *     * E  (--uibc [--dokun-dev /dev/input/event1]): WFD v1.1 GENERIC dokunmatik geri kanali.
 * - Kural 22: hicbir MAC, IP, SSID, Windows bilgisayar adi veya Source ID gunluge basilmaz.
 * - GLIBC <= 2.34 guvenli (strtol/strtoull kullanmaz).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <dirent.h>
#include <poll.h>
#include <time.h>
#include <sys/stat.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <linux/if_packet.h>
#include <linux/if_ether.h>
#include "kk_mice_mdns.h"
#include "kk_mpegts.h"
#include "kk_h264_dec.h"
#include "kk_imlec.h"
#include "kk_fb_sunum.h"
#include "kk_gpu_sunum.h"
#include "kk_edid.h"
#include "kk_uibc.h"
#include "kk_yan_panel.h"
#include "kk_olcum_perf.h"

#define KK_YUV_N	8
#define KK_FIFO_KAP	6
#define KK_RTP_HALKA_N	1024

struct kk_rtp_pkt {
	long long rx_us;
	uint16_t len;
	uint8_t veri[2048];
};

static volatile sig_atomic_t dur_istek = 0;

static void sig_yakala(int s)
{
	(void)s;
	dur_istek = 1;
}

static unsigned parse_u32(const char *s)
{
	unsigned v = 0;
	while (s && *s >= '0' && *s <= '9') {
		v = v * 10u + (unsigned)(*s - '0');
		s++;
	}
	return v;
}

static int parse_hex32(const char *s, unsigned *out)
{
	unsigned v = 0;
	int dig = 0;
	if (!s) return -1;
	while (*s == ' ' || *s == '\t') s++;
	while (*s) {
		unsigned d;
		if (*s >= '0' && *s <= '9') d = (unsigned)(*s - '0');
		else if (*s >= 'a' && *s <= 'f') d = (unsigned)(*s - 'a' + 10);
		else if (*s >= 'A' && *s <= 'F') d = (unsigned)(*s - 'A' + 10);
		else break;
		v = (v << 4) | d;
		dig++;
		s++;
	}
	if (!dig) return -1;
	*out = v;
	return 0;
}

static void wfd_cea_ad(unsigned cea, unsigned vesa, unsigned hh, char *out, size_t n)
{
	static const char *const cea_tab[17] = {
		"640x480p60", "720x480p60", "720x480i60", "720x576p50", "720x576i50",
		"1280x720p30", "1280x720p60", "1920x1080p30", "1920x1080p60", "1920x1080i60",
		"1280x720p25", "1280x720p50", "1920x1080p25", "1920x1080p50", "1920x1080i50",
		"1280x720p24", "1920x1080p24"
	};
	for (unsigned i = 0; i < 17u; i++) {
		if (cea & (1u << i)) {
			snprintf(out, n, "CEA[%u]=%s", i, cea_tab[i]);
			return;
		}
	}
	if (cea) { snprintf(out, n, "CEA=0x%08x", cea); return; }
	if (vesa) { snprintf(out, n, "VESA=0x%08x", vesa); return; }
	if (hh) { snprintf(out, n, "HH=0x%08x", hh); return; }
	snprintf(out, n, "yok");
}

static int m4_cea_fps(unsigned cea)
{
	/* CEA[5]=720p30, CEA[7]=1080p30, CEA[10]=720p25, CEA[12]=1080p25, CEA[15]=720p24, CEA[16]=1080p24 */
	if (cea & ((1u << 5) | (1u << 7)))
		return 30;
	if (cea & ((1u << 10) | (1u << 12)))
		return 25;
	if (cea & ((1u << 15) | (1u << 16)))
		return 24;
	if (cea & ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 6) | (1u << 8) | (1u << 9)))
		return 60;
	if (cea & ((1u << 3) | (1u << 4) | (1u << 11) | (1u << 13) | (1u << 14)))
		return 50;
	return 0;
}

static int m4_video_logla(const char *val, int *sec_h_out)
{
	char tok[7][32];
	int nt = 0;
	const char *p = val;
	unsigned nat = 0, pref = 0, prof = 0, lvl = 0, cea = 0, vesa = 0, hh = 0;
	const char *prof_s = "diger", *lvl_s = "diger";
	char secilen[48];

	while (*p && nt < 7) {
		while (*p == ' ' || *p == '\t') p++;
		if (!*p || *p == '\r' || *p == '\n') break;
		size_t l = 0;
		while (p[l] && p[l] != ' ' && p[l] != '\t' && p[l] != '\r' && p[l] != '\n' && l + 1 < sizeof(tok[0]))
			l++;
		memcpy(tok[nt], p, l);
		tok[nt][l] = '\0';
		nt++;
		p += l;
		while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
	}
	if (nt < 7) {
		printf("RTSP_RX M4_VIDEO eksik_alan=%d\n", nt);
		fflush(stdout);
		return 0;
	}
	parse_hex32(tok[0], &nat);
	parse_hex32(tok[1], &pref);
	parse_hex32(tok[2], &prof);
	parse_hex32(tok[3], &lvl);
	parse_hex32(tok[4], &cea);
	parse_hex32(tok[5], &vesa);
	parse_hex32(tok[6], &hh);
	if (prof == 0x01u) prof_s = "CBP";
	else if (prof == 0x02u) prof_s = "CHP";
	else if (prof == 0x03u) prof_s = "CBP+CHP";
	if (lvl == 0x01u) lvl_s = "L3.1";
	else if (lvl == 0x02u) lvl_s = "L3.2";
	else if (lvl == 0x04u) lvl_s = "L4.0";
	else if (lvl == 0x08u) lvl_s = "L4.1";
	else if (lvl == 0x10u) lvl_s = "L4.2";
	wfd_cea_ad(cea, vesa, hh, secilen, sizeof(secilen));
	int fps = m4_cea_fps(cea);
	if (sec_h_out) {
		if (cea & ((1u << 7) | (1u << 8) | (1u << 9) | (1u << 12) | (1u << 13) | (1u << 14) | (1u << 16)))
			*sec_h_out = 1080;
		else if (cea & ((1u << 5) | (1u << 6) | (1u << 10) | (1u << 11) | (1u << 15)))
			*sec_h_out = 720;
	}
	printf("RTSP_RX M4_VIDEO native=0x%02x pref=0x%02x prof=0x%02x(%s) lvl=0x%02x(%s) cea=0x%08x vesa=0x%08x hh=0x%08x secilen=%s fps=%d\n",
	       nat, pref, prof, prof_s, lvl, lvl_s, cea, vesa, hh, secilen, fps);
	fflush(stdout);
	return fps;
}

/* G150 B1: wfd_preferred_display_mode: p-clock H HB HSPOL HSW V VB VSPOL VSW ... */
static void m4_pref_mod_logla(const char *val)
{
	char tok[10][32];
	int nt = 0;
	const char *p = val;
	unsigned pclk = 0, hact = 0, hblk = 0, vact = 0, vblk = 0;

	while (*p && nt < 10) {
		while (*p == ' ' || *p == '\t') p++;
		if (!*p || *p == '\r' || *p == '\n') break;
		size_t l = 0;
		while (p[l] && p[l] != ' ' && p[l] != '\t' && p[l] != '\r' && p[l] != '\n' && l + 1 < sizeof(tok[0]))
			l++;
		memcpy(tok[nt], p, l);
		tok[nt][l] = '\0';
		nt++;
		p += l;
		while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
	}
	if (nt >= 7 &&
	    parse_hex32(tok[0], &pclk) == 0 && parse_hex32(tok[1], &hact) == 0 &&
	    parse_hex32(tok[2], &hblk) == 0 && parse_hex32(tok[5], &vact) == 0 &&
	    parse_hex32(tok[6], &vblk) == 0) {
		unsigned long long htot = (unsigned long long)hact + hblk;
		unsigned long long vtot = (unsigned long long)vact + vblk;
		double hz = (htot > 0 && vtot > 0) ? ((double)pclk * 10000.0 / (double)(htot * vtot)) : 0.0;
		printf("RTSP_RX M4_PREF_MOD w=%u h=%u hz=%.2f pclk_10khz=%u htot=%llu vtot=%llu\n",
		       hact, vact, hz, pclk, htot, vtot);
	} else {
		printf("RTSP_RX M4_PREF_MOD alan=%d\n", nt);
	}
	fflush(stdout);
}

static int parse_ipv4(const char *s, unsigned char out[4])
{
	unsigned part = 0, val = 0, dig = 0;
	if (!s) return -1;
	while (*s) {
		if (*s >= '0' && *s <= '9') {
			val = val * 10u + (unsigned)(*s - '0');
			if (val > 255u) return -1;
			dig++;
		} else if (*s == '.') {
			if (!dig || part >= 3u) return -1;
			out[part++] = (unsigned char)val;
			val = 0; dig = 0;
		} else {
			return -1;
		}
		s++;
	}
	if (!dig || part != 3u) return -1;
	out[3] = (unsigned char)val;
	return 0;
}

static long long mono_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000LL;
}

static long long now_ms(void)
{
	return mono_us() / 1000LL;
}

static long uptime_sn(void)
{
	char b[64];
	int fd = open("/proc/uptime", O_RDONLY | O_CLOEXEC);
	ssize_t n;
	long v = 0;

	if (fd < 0)
		return (long)(now_ms() / 1000LL);
	n = read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n <= 0)
		return (long)(now_ms() / 1000LL);
	b[n] = '\0';
	for (ssize_t i = 0; i < n && b[i] >= '0' && b[i] <= '9'; i++)
		v = v * 10 + (b[i] - '0');
	return v;
}

static int nb_yap(int fd)
{
	int fl = fcntl(fd, F_GETFL, 0);
	if (fl < 0) return -1;
	return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static int tam_yaz(int fd, const void *buf, size_t len)
{
	const unsigned char *p = buf;
	size_t off = 0;
	int deneme = 0;

	while (off < len && deneme < 200) {
		ssize_t w = send(fd, p + off, len - off, MSG_NOSIGNAL);
		if (w > 0) {
			off += (size_t)w;
		} else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			usleep(5000);
			deneme++;
		} else if (w < 0 && errno == EINTR) {
			continue;
		} else {
			return -1;
		}
	}
	return off == len ? 0 : -1;
}

struct yuv_yuva {
	uint8_t *y, *u, *v;
	size_t y_kap, uv_kap;
	int w, h, sy, su, sv;
	enum kk_pix_fmt fmt;
	long long t_rtp_us;	/* G163-D: bu karenin ilk RTP paketi varis zamani */
};

struct e3_durum {
	const char *iface;
	int sim_mod;
	unsigned sim_mdns_port;
	unsigned mice_port;
	unsigned wfd_rtsp_port;		/* G154-C: standart WFD Miracast TCP 7236 dinleyici (--wfd-p2p) */
	unsigned rtp_port;
	unsigned sure_sn;
	unsigned rtp_timeout_ms;	/* G158-A1: sessizlik zaman asimi (varsayilan 1800 ms < 2 sn) */
	int yatay;			/* 1 = 90° CW (yatay_sag / dikey monitor), 2 = 270° CW (yatay_sol), 0 = 0° */
	char yon_ad[16];		/* "dikey" | "yatay_sag" | "yatay_sol" */
	const char *yon_dosya;		/* G158-C3: canli yon dosyasi (/var/lib/kk-kok/ekran-yon) */
	long long son_ayar_ms;
	int threads;
	int fb_yok;
	int drm_iste;
	int gpu_iste;
	int gpu_aktif;
	int vsync_iste;

	/* G150 ayri bayrakli ozellikler */
	int pref_mod;			/* B1: --pref-mod (preferred-display-mode-supported=01) */
	enum kk_edid_profil edid_profil;/* B1/B5: --edid-oran / --edid-tam / --edid-olcek */
	uint32_t edid_ppi;		/* B5: 0 = 145x68 mm, >0 = hedef ppi (varsayilan 190) */
	int bicim_degis;		/* B2: --bicim-degis */
	int idr_acik;			/* B4: --idr */
	struct kk_imlec_durum imlec;	/* B3: --imlec */
	struct kk_uibc_durum uibc;	/* E : --uibc / --uibc-tam */
	int uibc_evs[4];
	char uibc_ev_ad[4][24];
	long long uibc_son_tara_ms;
	const char *dokun_dev;

	enum kk_olcek_kip olcek;
	const char *olcek_dosya;
	const char *video_fmt;
	const char *durum_dosya;
	char kaynak_ad[64]; /* Kural 22a: YALNIZ tmpfs durum dosyasina, ASLA gunluge basilmaz */
	unsigned long anlik_fps_coz;
	unsigned long anlik_fps_ciz;

	unsigned char wlan_ip[4];
	int ifidx;
	int mdns_fd;
	int unicast_fd;
	int listen_fd;
	int wfd_listen_fd;
	int mice_fd;
	int rtsp_fd;
	int rtp_fd;
	int rtsp_baglaniyor;

	struct in_addr peer_ip;
	int peer_ip_var;
	unsigned peer_rtsp_port;

	unsigned char mice_rx[4096];
	size_t mice_rx_n;

	char rtsp_rx[16384];
	size_t rtsp_rx_n;
	int rtsp_cseq;
	int rtsp_bekleyen;
	char rtsp_url[256];
	char rtsp_sess[128];
	int rtsp_akis;
	int rtsp_m2_gonderildi;

	/* B4 IDR istek durumu */
	long long son_idr_ms;
	int idr_bekleyen_cseq;
	unsigned long idr_istek;
	unsigned long idr_yanit_ok;

	/* B2 oturum ici bicim degisimi */
	unsigned long bicim_degis_say;
	unsigned long pref_mod_rx_say;

	long long mdns_ts[2];
	unsigned mdns_ts_i;

	/* E3 video + ekran */
	struct kk_ts_coz ts;
	struct kk_h264_dec dec;
	struct kk_fb_sunum fb;
	struct kk_gpu_sunum gpu;
	int fb_acik;
	int ekran_alinmis;
	int ozet_yazildi;		/* G162-A3: uibc-ozet sifirlanmadan once yazildi */
	long son_uyanik_sn;
	long long son_rtp_ms;
	long long son_isi_ms;

	/* G162-A2: Ayri UDP alim is parcacigi (8 MB SO_RCVBUF + halka tampon) + ayri cozme is parcacigi */
	struct kk_rtp_pkt *rtp_halka;
	int rtp_bas, rtp_say;
	unsigned long rtp_halka_tasma;
	pthread_mutex_t rtp_mtx;
	pthread_cond_t rtp_cv;
	pthread_mutex_t coz_mtx;	/* ts + dec tek sahipligi */
	pthread_t rtp_th;
	pthread_t coz_th;
	int boru_acik;
	int boru_dur;
	int idr_istek_bayrak;
	char idr_istek_neden[32];
	int thread_tip_tercih;		/* 0=oto (dilim>1 slice, dilim==1 frame), 1=slice, 2=frame */
	int dilim_bakildi;
	int coz_yapilandir_h;		/* G163-D: cozucu hangi yukseklik+akicilik icin kuruldu */
	int coz_yapilandir_ak;
	long long au_rtp_us;		/* G163-D: mevcut AU ilk RTP varis zamani */
	long long coz_ts_q[16];		/* G163-D: cozucu boru hatti zaman damgasi FIFO */
	int coz_ts_bas, coz_ts_say;

	/* E3 goruntu sayaclari */
	unsigned long kare_coz;
	unsigned long kare_ciz;
	unsigned long kare_dusen;
	unsigned long long coz_top_us;
	unsigned long long ciz_top_us;
	unsigned long long vbl_top_us;
	long long akis_bas_ms;
	long long akis_son_ms;
	long long son_rapor_ms;
	unsigned long son_rapor_coz;
	unsigned long son_rapor_ciz;
	unsigned long son_rapor_bayt;
	int son_w, son_h;
	int dosya_mod;

	/* G159-A/B/D: Akicilik, performans kipi, yan paneller ve oturum olcumu */
	int akicilik;			/* 0 = hizli, 1 = akici (2-3 kare FIFO tampon + vsync) */
	const char *akicilik_dosya;
	int yanpanel_acik;		/* 1 = Sigdir kipinde yan paneller acik (varsayilan 1) */
	const char *yanpanel_dosya;
	struct kk_yp_durum yp;
	pthread_mutex_t yp_mtx;
	int yp_mtx_var;
	long long yp_son_ms;
	long long yp_wifi_son_ms;
	int yp_slot_aktif;
	int yp_slot_x, yp_slot_y;
	int yp_slot_yan;		/* 1 = mevcut parmak yan bantta basladi (Windows'a gitmez) */
	int yp_slot_dugme;		/* -1 veya 0..6 */
	int yp_slot_sol_kutu;		/* -1 veya 0..3 */
	int yp_slot_kart;		/* 1 = mevcut parmak acik kart ustunde/kapatmada */
	unsigned long yp_panel_tik;

	/* G164-F: Arka plan (RTSP canli), 5 sn kaydirma sag bant, kucuk kartlar (8 sn), 10 sn sarj onayi */
	int arkaplan;
	int lat_mgmt_istendi;		/* G186-E2: MS-WFDPE gecikme yonetimi (varsayilan 1) */
	int lat_mgmt_aktif;		/* G186-E2: M4'te Windows gecikme yonetimini etkinlestirdi */
	long long yp_gecici_son_ms;
	int yp_kaydir_aktif;
	int yp_kaydir_bas_ux;
	long long yp_kart_son_ms;
	long long yp_sarj_onay_son_ms;
	int ibat_hist[30];
	int ibat_hist_n, ibat_hist_pos;
	long long ibat_hist_son_ms;
	long long komut_son_ms;

	struct kk_olcum olcum;
	struct kk_perf perf;
	long long son_olcum_yaz_ms;
	const char *olcum_run_yol;
	const char *olcum_kal_yol;
	const char *uibc_run_yol;
	const char *uibc_kal_yol;

	/* 8-yuvali asenkron sunum (Hizli: latest-frame-wins; Akici: 6-kare FIFO, 3-kare ondoldur) + B3 imlec */
	struct yuv_yuva yuva[KK_YUV_N];
	int idx_yaz, idx_hazir, idx_ciz;
	int hazir_var;
	int fifo[KK_FIFO_KAP];
	int fifo_bas, fifo_say;
	int fifo_ondoldur;
	int fifo_basladi;		/* G161-B4: ilk kare cizildikten sonra underrun'da yeniden ondoldurma yok */
	long long fifo_ilk_us;
	long long fifo_son_gelis_us;
	int m4_fps;			/* G161-B4: M4 wfd_video_formats muzakere edilen fps (30/60) */
	int m4_sec_h;			/* G163-D: M4 wfd_video_formats secilen yukseklik (720/1080) */
	long long fps_pen_bas_us;	/* G161-B4: 500 ms pencere baslangici */
	unsigned fps_pen_kare;
	int son_500ms_fps;
	long long son_sunum_us;
	long long son_vbl_ts_us;	/* G161-B4: DRM page_flip vblank zaman damgasi takibi */
	int imlec_kirli;
	long long imlec_istek_us;
	struct kk_imlec_goruntu imlec_kopya;
	unsigned long imlec_ciz_say;
	unsigned long long imlec_gec_top_us;
	int sunum_acik, sunum_dur, sunum_mesgul;
	pthread_mutex_t sunum_mtx;
	pthread_cond_t sunum_cv_hazir;
	pthread_cond_t sunum_cv_bos;
	pthread_t sunum_th;

	/* E2 protokol sayaclari */
	unsigned long mdns_rx_sorgu, mdns_tx_duyuru, mdns_tx_yanit, mdns_tx_veda;
	unsigned long mice_kabul, mice_src_ready, mice_stop, mice_sec_red, mice_err;
	unsigned long rtsp_m1, rtsp_m2, rtsp_m3, rtsp_m4, rtsp_m5, rtsp_m6, rtsp_m7, rtsp_m16, rtsp_teardown;
};

/* --- Kabuk ekran devretme & bekci uyanik-tut --- */
static const char *ekran_dosya_yol(void)
{
	const char *e = getenv("KK_MICE_EKRAN_DOSYA");
	return (e && e[0]) ? e : "/run/kk-mice/ekran-aktif";
}

static void ekran_uyandir(struct e3_durum *st)
{
	const char *rd = getenv("KK_IDLE_RUN");
	char yol[300];
	unsigned char ev[24];
	int fd;

	if (st->sim_mod)
		return;
	if (!rd || !rd[0])
		rd = "/run/kk-idle";
	snprintf(yol, sizeof(yol), "%s/olay", rd);
	memset(ev, 0, sizeof(ev));
	ev[16] = 1; ev[17] = 0;
	ev[18] = 143; ev[19] = 0;
	ev[20] = 1;
	fd = open(yol, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd >= 0) {
		ssize_t w = write(fd, ev, sizeof(ev));
		(void)w;
		close(fd);
	}
}

static void uyanik_tazele(struct e3_durum *st);
static int uibc_ev_tara(struct e3_durum *st);
static void uibc_evleri_kapat(struct e3_durum *st);
static void yp_tazele(struct e3_durum *st, int zorla);
static void olcum_ve_uibc_kaydet(struct e3_durum *st, int kalici);
static void rtsp_teardown_gonder(struct e3_durum *st);
static void rtsp_kapat(struct e3_durum *st);
static void mice_istemci_kapat(struct e3_durum *st);

static void ekran_al(struct e3_durum *st)
{
	char tmp[320], b[32];
	const char *hedef = ekran_dosya_yol();
	const char *sl;
	int fd, n;

	if (st->ekran_alinmis)
		return;
	sl = strrchr(hedef, '/');
	if (sl && sl > hedef) {
		char dir[300];
		size_t dl = (size_t)(sl - hedef);
		if (dl < sizeof(dir)) {
			memcpy(dir, hedef, dl);
			dir[dl] = '\0';
			mkdir(dir, 0755);
		}
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", hedef);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd >= 0) {
		n = snprintf(b, sizeof(b), "%ld\n", (long)getpid());
		if (write(fd, b, (size_t)n) == n) {
			close(fd);
			rename(tmp, hedef);
		} else {
			close(fd);
			unlink(tmp);
		}
	}
	st->ekran_alinmis = 1;
	st->son_rtp_ms = now_ms();
	st->son_olcum_yaz_ms = st->son_rtp_ms;
	st->yp_slot_aktif = 0;
	st->yp_slot_yan = 0;
	st->yp_slot_dugme = -1;
	if (st->sunum_acik) {
		pthread_mutex_lock(&st->sunum_mtx);
		st->fifo_ondoldur = 1;
		st->fifo_basladi = 0;
		st->fifo_ilk_us = 0;
		st->son_vbl_ts_us = 0;
		st->fps_pen_bas_us = 0;
		st->fps_pen_kare = 0;
		st->son_500ms_fps = 0;
		pthread_mutex_unlock(&st->sunum_mtx);
	}
	if (st->gpu_aktif)
		st->gpu.son_flip_vbl_us = 0;
	kk_perf_ac(&st->perf, st->sim_mod);
	kk_olcum_sifirla(&st->olcum, st->sim_mod, st->iface);
	if (!st->sim_mod)
		uibc_ev_tara(st);
	yp_tazele(st, 1);
	ekran_uyandir(st);
	uyanik_tazele(st);
	printf("E3_EKRAN durum=alindi\n");
	fflush(stdout);
}

static void durum_dosya_yaz(struct e3_durum *st, const char *durum_s)
{
	char tmp[320], buf[512];
	int fd, n;

	if (!st->durum_dosya || !st->durum_dosya[0])
		return;
	const char *sl = strrchr(st->durum_dosya, '/');
	if (sl && sl > st->durum_dosya) {
		char dir[300];
		size_t dl = (size_t)(sl - st->durum_dosya);
		if (dl < sizeof(dir)) {
			memcpy(dir, st->durum_dosya, dl);
			dir[dl] = '\0';
			mkdir(dir, 0755);
		}
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", st->durum_dosya);
	n = snprintf(buf, sizeof(buf),
		     "durum=%s\nkaynak=%s\nw=%d\nh=%d\nfps_coz=%lu\nfps_ciz=%lu\ndusen=%lu\nrtp_pkt=%lu\n",
		     durum_s, st->kaynak_ad[0] ? st->kaynak_ad : "-",
		     st->son_w, st->son_h, st->anlik_fps_coz, st->anlik_fps_ciz,
		     st->kare_dusen, st->ts.rtp_pkt);
	if (n <= 0 || (size_t)n >= sizeof(buf))
		return;
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd >= 0) {
		if (write(fd, buf, (size_t)n) == n) {
			close(fd);
			rename(tmp, st->durum_dosya);
		} else {
			close(fd);
			unlink(tmp);
		}
	}
}

static void utf16le_kaynak_coz(const unsigned char *in, size_t len, char *out, size_t max_out)
{
	size_t o = 0;

	if (!out || max_out == 0)
		return;
	for (size_t i = 0; i + 1 < len && o + 1 < max_out; i += 2) {
		unsigned ch = (unsigned)in[i] | ((unsigned)in[i + 1] << 8);
		if (ch == 0)
			break;
		if (ch >= 32u && ch <= 126u && ch != '\n' && ch != '\r')
			out[o++] = (char)ch;
		else if (ch >= 128u)
			out[o++] = '?';
	}
	out[o] = '\0';
}

static void sunum_bosa_bekle(struct e3_durum *st);

static void ekran_birak(struct e3_durum *st)
{
	if (!st->ekran_alinmis)
		return;
	if (!st->ozet_yazildi)
		olcum_ve_uibc_kaydet(st, 1);	/* G161-5 / G162-A3: kalici yere YALNIZ oturum sonu ozeti */
	st->ozet_yazildi = 0;
	sunum_bosa_bekle(st);
	if (st->gpu_aktif)
		kk_gpu_orig_geri(&st->gpu);
	if (st->fb_acik && st->fb.drm_aktif)
		kk_drm_orig_geri(&st->fb);
	unlink(ekran_dosya_yol());
	st->ekran_alinmis = 0;
	st->fb.siyah_temiz = 0;
	uibc_evleri_kapat(st);
	kk_perf_kapat(&st->perf);
	printf("E3_EKRAN durum=birakildi\n");
	fflush(stdout);
}

static void uyanik_tazele(struct e3_durum *st)
{
	const char *rd = getenv("KK_IDLE_RUN");
	char tmp[300], hedef[300], b[32];
	long simdi = uptime_sn();
	int fd, n;

	if (st->sim_mod && (!rd || !rd[0]))
		return;
	if (!rd || !rd[0])
		rd = "/run/kk-idle";
	if (simdi - st->son_uyanik_sn < 25)
		return;
	snprintf(tmp, sizeof(tmp), "%s/uyanik-tut.e3.tmp", rd);
	snprintf(hedef, sizeof(hedef), "%s/uyanik-tut", rd);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return;
	n = snprintf(b, sizeof(b), "%ld\n", simdi + 120L);
	if (write(fd, b, (size_t)n) == n) {
		close(fd);
		if (rename(tmp, hedef) == 0)
			st->son_uyanik_sn = simdi;
		return;
	}
	close(fd);
	unlink(tmp);
}

static int soc_sicaklik_mc(void)
{
	char b[32];
	int fd = open("/sys/class/thermal/thermal_zone0/temp", O_RDONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	b[n] = '\0';
	return (int)parse_u32(b);
}

static enum kk_olcek_kip olcek_coz(const char *s)
{
	if (!s) return KK_OLCEK_SIGDIR;
	if (!strcmp(s, "doldur") || !strcmp(s, "1")) return KK_OLCEK_DOLDUR;
	if (!strcmp(s, "uzat") || !strcmp(s, "2")) return KK_OLCEK_UZAT;
	if (!strcmp(s, "panel") || !strcmp(s, "3")) return KK_OLCEK_PANEL;
	return KK_OLCEK_SIGDIR;
}

static const char *olcek_ad(enum kk_olcek_kip o)
{
	if (o == KK_OLCEK_DOLDUR) return "doldur";
	if (o == KK_OLCEK_UZAT) return "uzat";
	if (o == KK_OLCEK_PANEL) return "panel";
	return "sigdir";
}

static enum kk_edid_profil edid_profil_coz(const char *s)
{
	if (!s) return KK_EDID_YOK;
	if (!strcmp(s, "akici")) return KK_EDID_AKICI;
	if (!strcmp(s, "keskin")) return KK_EDID_KESKIN;
	if (!strcmp(s, "panel")) return KK_EDID_PANEL;
	if (!strcmp(s, "16x9")) return KK_EDID_16X9;
	if (!strcmp(s, "b1b")) return KK_EDID_B1B;
	return KK_EDID_YOK;
}

static const char *edid_profil_ad(enum kk_edid_profil p)
{
	if (p == KK_EDID_AKICI) return "akici";
	if (p == KK_EDID_KESKIN) return "keskin";
	if (p == KK_EDID_PANEL) return "panel";
	if (p == KK_EDID_16X9) return "16x9";
	if (p == KK_EDID_B1B) return "b1b";
	return "yok";
}

static int yon_coz(const char *s, char *ad_out, size_t ad_n)
{
	/* G158-C3: dikey kilitte de dikeye cevrilmis monitor gibi 90° CW (rot=1);
	 * yatay_sag (kablo sagda) = 90° CW (rot=1); yatay_sol (kablo solda) = 270° CW (rot=2).
	 */
	if (s && !strcmp(s, "yatay_sol")) {
		if (ad_out) snprintf(ad_out, ad_n, "yatay_sol");
		return 2;
	}
	if (s && !strcmp(s, "dikey")) {
		if (ad_out) snprintf(ad_out, ad_n, "dikey");
		return 1;
	}
	if (s && !strcmp(s, "dikey0")) {
		if (ad_out) snprintf(ad_out, ad_n, "dikey0");
		return 0;
	}
	if (ad_out) snprintf(ad_out, ad_n, "yatay_sag");
	return 1;
}

static void yon_dosya_denetle(struct e3_durum *st)
{
	char b[32], yeni_ad[16];
	int fd;
	ssize_t n;

	if (!st->yon_dosya || !st->yon_dosya[0])
		return;
	fd = open(st->yon_dosya, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	n = read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n <= 0)
		return;
	b[n] = '\0';
	while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == '\r' || b[n - 1] == ' '))
		b[--n] = '\0';
	int yeni_rot = yon_coz(b, yeni_ad, sizeof(yeni_ad));
	if (yeni_rot != st->yatay || strcmp(yeni_ad, st->yon_ad) != 0) {
		if (st->sunum_acik)
			pthread_mutex_lock(&st->sunum_mtx);
		st->yatay = yeni_rot;
		snprintf(st->yon_ad, sizeof(st->yon_ad), "%s", yeni_ad);
		if (st->sunum_acik)
			pthread_mutex_unlock(&st->sunum_mtx);
		printf("E3_YON yeni=%s rot=%d\n", st->yon_ad, st->yatay);
		fflush(stdout);
	}
}

static void olcek_dosya_denetle(struct e3_durum *st)
{
	char b[32];
	int fd;
	ssize_t n;

	if (!st->olcek_dosya || !st->olcek_dosya[0])
		return;
	fd = open(st->olcek_dosya, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	n = read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n <= 0)
		return;
	b[n] = '\0';
	while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == '\r' || b[n - 1] == ' '))
		b[--n] = '\0';
	enum kk_olcek_kip yeni = olcek_coz(b);
	if (yeni != st->olcek) {
		if (st->sunum_acik)
			pthread_mutex_lock(&st->sunum_mtx);
		st->olcek = yeni;
		if (st->sunum_acik)
			pthread_mutex_unlock(&st->sunum_mtx);
		printf("E3_OLCEK yeni=%s\n", olcek_ad(yeni));
		fflush(stdout);
		yp_tazele(st, 1);
	}
}

static void akicilik_dosya_denetle(struct e3_durum *st)
{
	char b[32];
	int fd;
	ssize_t n;

	if (!st->akicilik_dosya || !st->akicilik_dosya[0])
		return;
	fd = open(st->akicilik_dosya, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	n = read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n <= 0)
		return;
	b[n] = '\0';
	while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == '\r' || b[n - 1] == ' '))
		b[--n] = '\0';
	int yeni = (!strcmp(b, "akici") || !strcmp(b, "1")) ? 1 : 0;
	if (yeni != st->akicilik) {
		if (st->sunum_acik)
			pthread_mutex_lock(&st->sunum_mtx);
		st->akicilik = yeni;
		st->fifo_say = 0;
		st->fifo_bas = 0;
		st->fifo_ondoldur = 1;
		if (st->sunum_acik)
			pthread_mutex_unlock(&st->sunum_mtx);
		printf("E3_AKICILIK yeni=%s\n", yeni ? "akici" : "hizli");
		fflush(stdout);
	}
}

static void yanpanel_dosya_denetle(struct e3_durum *st)
{
	char b[32];
	int fd;
	ssize_t n;

	if (!st->yanpanel_dosya || !st->yanpanel_dosya[0])
		return;
	fd = open(st->yanpanel_dosya, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	n = read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n <= 0)
		return;
	b[n] = '\0';
	while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == '\r' || b[n - 1] == ' '))
		b[--n] = '\0';
	int yeni = (!strcmp(b, "kapali") || !strcmp(b, "0")) ? 0 : 1;
	if (yeni != st->yanpanel_acik) {
		st->yanpanel_acik = yeni;
		printf("E3_YANPANEL yeni=%s\n", yeni ? "acik" : "kapali");
		fflush(stdout);
		yp_tazele(st, 1);
	}
}

static const char *arkaplan_dosya_yol(void)
{
	const char *e = getenv("KK_MICE_ARKAPLAN_DOSYA");
	return (e && e[0]) ? e : "/run/kk-mice/arkaplan";
}

static const char *komut_dosya_yol(void)
{
	const char *e = getenv("KK_MICE_KOMUT_DOSYA");
	return (e && e[0]) ? e : "/run/kk-mice/komut";
}

static const char *uibc_tus_dosya_yol(void)
{
	const char *e = getenv("KK_MICE_UIBC_TUS_DOSYA");
	return (e && e[0]) ? e : "/run/kk-mice/uibc-tus";
}

static void dosya_metin_yaz(const char *yol, const char *metin)
{
	char tmp[320];
	snprintf(tmp, sizeof(tmp), "%s.tmp", yol);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) return;
	size_t l = strlen(metin);
	if (l > 0) { ssize_t w = write(fd, metin, l); (void)w; }
	close(fd);
	if (rename(tmp, yol) != 0) unlink(tmp);
}

static void rtsp_idr_iste(struct e3_durum *st, const char *neden);

static void arkaplan_gec(struct e3_durum *st, int wifi_ac)
{
	if (!st->rtsp_akis || st->arkaplan)
		return;
	st->arkaplan = 1;
	if (st->yp_mtx_var) pthread_mutex_lock(&st->yp_mtx);
	st->yp.kart_tip = KK_YP_KART_YOK;
	st->yp.sarj_onay_kip = -1;
	st->yp.basili_dugme = -1;
	if (st->yp_mtx_var) pthread_mutex_unlock(&st->yp_mtx);
	st->yp_gecici_son_ms = 0;
	st->yp_kart_son_ms = 0;
	st->yp_sarj_onay_son_ms = 0;

	sunum_bosa_bekle(st);
	if (st->gpu_aktif)
		kk_gpu_orig_geri(&st->gpu);
	if (st->fb_acik && st->fb.drm_aktif)
		kk_drm_orig_geri(&st->fb);
	unlink(ekran_dosya_yol());
	st->ekran_alinmis = 0;
	st->fb.siyah_temiz = 0;
	uibc_evleri_kapat(st);
	dosya_metin_yaz(arkaplan_dosya_yol(), wifi_ac ? "1:wifi\n" : "1\n");
	durum_dosya_yaz(st, "arkaplan");
	printf("E3_ARKAPLAN gecti wifi=%d\n", wifi_ac);
	fflush(stdout);
}

static void arkaplan_don(struct e3_durum *st)
{
	if (!st->arkaplan)
		return;
	st->arkaplan = 0;
	unlink(arkaplan_dosya_yol());
	if (st->rtsp_akis && st->fb_acik) {
		ekran_al(st);
		st->son_rtp_ms = now_ms();
		durum_dosya_yaz(st, "akis");
		rtsp_idr_iste(st, "onplan");
		yp_tazele(st, 1);
		printf("E3_ARKAPLAN dondu idr_istendi=1\n");
		fflush(stdout);
	}
}

static int wifi_ssid_oku_ekran(const char *iface, char *out, size_t omax)
{
	/* Kural 22a: SSID yalniz cihaz ekraninda gosterilir, gunluge ASLA yazilmaz! */
	char cmd[128], sat[128];
	out[0] = '\0';
	snprintf(cmd, sizeof(cmd), "iw dev %.15s link 2>/dev/null", (iface && iface[0]) ? iface : "wlan0");
	FILE *fp = popen(cmd, "r");
	if (!fp) return -1;
	while (fgets(sat, sizeof(sat), fp)) {
		char *p = strstr(sat, "SSID:");
		if (p) {
			p += 5;
			while (*p == ' ' || *p == '\t') p++;
			size_t l = strlen(p);
			while (l > 0 && (p[l - 1] == '\n' || p[l - 1] == '\r')) p[--l] = '\0';
			snprintf(out, omax, "%s", p);
			break;
		}
	}
	pclose(fp);
	return out[0] ? 0 : -1;
}

static void sarj_kip_uygula(int mobil)
{
	const char *val = mobil ? "mobil\n" : "sunucu\n";
	int fd = open("/sys/bus/i2c/devices/0-006b/sarj/kip", O_WRONLY | O_CLOEXEC);
	if (fd >= 0) {
		ssize_t w = write(fd, val, strlen(val));
		(void)w;
		close(fd);
	}
	dosya_metin_yaz("/var/lib/kk-kok/sarj-kip", val);
	printf("YP_SARJ_KIP uygulandi=%s\n", mobil ? "mobil" : "sunucu");
	fflush(stdout);
}

static void yp_tazele(struct e3_durum *st, int zorla)
{
	long long now = now_ms();
	int gorunur = (st->olcek == KK_OLCEK_SIGDIR && st->yanpanel_acik && st->yatay != 0) ? 1 : 0;
	int sag_gor = (gorunur || (st->yatay != 0 && st->yp_gecici_son_ms > 0 && now < st->yp_gecici_son_ms)) ? 1 : 0;
	int uibc_h = (st->uibc.etkin && st->uibc.tcp_fd >= 0 && !st->uibc.baglaniyor) ? 1 : 0;

	if (st->yp_gecici_son_ms > 0 && now >= st->yp_gecici_son_ms) {
		st->yp_gecici_son_ms = 0;
		zorla = 1;
	}
	if (st->yp.kart_tip != KK_YP_KART_YOK && st->yp_kart_son_ms > 0 && now >= st->yp_kart_son_ms) {
		st->yp.kart_tip = KK_YP_KART_YOK;
		st->yp.sarj_onay_kip = -1;
		st->yp_kart_son_ms = 0;
		st->yp_sarj_onay_son_ms = 0;
		zorla = 1;
	}
	if (st->yp.sarj_onay_kip >= 0 && st->yp_sarj_onay_son_ms > 0 && now >= st->yp_sarj_onay_son_ms) {
		st->yp.sarj_onay_kip = -1;
		st->yp.sarj_onay_kalan = 0;
		st->yp_sarj_onay_son_ms = 0;
		zorla = 1;
	}

	if (!zorla && (now - st->yp_son_ms) < 1000 &&
	    gorunur == st->yp.gorunur && sag_gor == st->yp.sag_gorunur &&
	    uibc_h == st->yp.uibc_hazir && st->yatay == st->yp.yatay)
		return;
	st->yp_son_ms = now;

	int wifi_freq = st->yp.wifi_freq;
	int wifi_rssi = st->yp.wifi_rssi;
	if ((gorunur || sag_gor) && !st->sim_mod && (zorla || now - st->yp_wifi_son_ms >= 5000)) {
		kk_wifi_sinyal_oku(st->iface, &wifi_freq, &wifi_rssi);
		if (st->yp.kart_tip == KK_YP_KART_WIFI)
			wifi_ssid_oku_ekran(st->iface, st->yp.wifi_ssid, sizeof(st->yp.wifi_ssid));
		st->yp_wifi_son_ms = now;
	}

	char saat[8] = "--:--";
	char tarih[16] = "-- ---";
	int pil_y = -1;
	char pil_d = '?';
	int soc_c = 0;
	int pil_mv = st->yp.pil_mv, pil_ma = st->yp.pil_ma;
	int pil_tx10 = st->yp.pil_temp_x10, pil_vbus = st->yp.pil_vbus;
	int sarj_kip = st->yp.sarj_kip;

	if (gorunur || sag_gor) {
		static const char *const aylar[12] = {
			"Oca", "\xC5\x9Eub", "Mar", "Nis", "May", "Haz",
			"Tem", "A\xC4\x9Fu", "Eyl", "Eki", "Kas", "Ara"
		};
		time_t tt = time(NULL);
		struct tm lt;
		if (localtime_r(&tt, &lt)) {
			snprintf(saat, sizeof(saat), "%02d:%02d", lt.tm_hour, lt.tm_min);
			int mon = (lt.tm_mon >= 0 && lt.tm_mon < 12) ? lt.tm_mon : 0;
			snprintf(tarih, sizeof(tarih), "%d %s", lt.tm_mday, aylar[mon]);
		}
		if (!st->sim_mod) {
			char b[384];
			if (kk_sys_oku("/sys/bus/i2c/devices/0-006b/sarj/yuzde", b, sizeof(b)) == 0)
				pil_y = kk_parse_s32(b);
			else if (kk_sys_oku("/sys/class/power_supply/Battery/capacity", b, sizeof(b)) == 0)
				pil_y = kk_parse_s32(b);
			if (kk_sys_oku("/sys/bus/i2c/devices/0-006b/sarj/durum", b, sizeof(b)) == 0) {
				if (strstr(b, "dolduruyor=1") || strstr(b, "durum=SARJ"))
					pil_d = '+';
				else if (strstr(b, "durum=DOLU") || (pil_y >= 100 && strstr(b, "vbus=1")))
					pil_d = '=';
				else
					pil_d = '-';
				char *p;
				if ((p = strstr(b, "vbus=")) != NULL) pil_vbus = kk_parse_s32(p + 5);
				if ((p = strstr(b, "vbat=")) != NULL) pil_mv = kk_parse_s32(p + 5);
				if ((p = strstr(b, "ibat=")) != NULL) pil_ma = kk_parse_s32(p + 5);
				if ((p = strstr(b, "pil=")) != NULL) pil_tx10 = kk_parse_s32(p + 4) / 100;
			}
			if (kk_sys_oku("/sys/bus/i2c/devices/0-006b/sarj/kip", b, sizeof(b)) == 0)
				sarj_kip = strstr(b, "mobil") ? 1 : 0;
			if (now - st->ibat_hist_son_ms >= 5000 || st->ibat_hist_n == 0) {
				st->ibat_hist[st->ibat_hist_pos] = pil_ma;
				st->ibat_hist_pos = (st->ibat_hist_pos + 1) % 30;
				if (st->ibat_hist_n < 30) st->ibat_hist_n++;
				st->ibat_hist_son_ms = now;
			}
			int tmc = soc_sicaklik_mc();
			if (tmc > 0) soc_c = tmc / 1000;
		}
	}

	int ort_ma = pil_ma;
	if (st->ibat_hist_n > 0) {
		long sum = 0;
		for (int i = 0; i < st->ibat_hist_n; i++) sum += st->ibat_hist[i];
		ort_ma = (int)(sum / st->ibat_hist_n);
	}

	if (st->yp_mtx_var) pthread_mutex_lock(&st->yp_mtx);
	st->yp.gorunur = gorunur;
	st->yp.sag_gorunur = sag_gor;
	st->yp.yatay = st->yatay;
	st->yp.uibc_hazir = uibc_h;
	if (gorunur || sag_gor) {
		snprintf(st->yp.saat, sizeof(st->yp.saat), "%s", saat);
		snprintf(st->yp.tarih, sizeof(st->yp.tarih), "%s", tarih);
		st->yp.pil_yuzde = pil_y;
		st->yp.pil_durum = pil_d;
		st->yp.wifi_freq = wifi_freq;
		st->yp.wifi_rssi = wifi_rssi;
		st->yp.soc_c = soc_c;
		st->yp.pil_mv = pil_mv;
		st->yp.pil_ma = pil_ma;
		st->yp.pil_ort_ma = ort_ma;
		st->yp.pil_temp_x10 = pil_tx10;
		st->yp.pil_vbus = pil_vbus;
		st->yp.sarj_kip = sarj_kip;
		if (st->yp.sarj_onay_kip >= 0 && st->yp_sarj_onay_son_ms > now)
			st->yp.sarj_onay_kalan = (int)((st->yp_sarj_onay_son_ms - now + 999) / 1000);
		else
			st->yp.sarj_onay_kalan = 0;
		kk_yp_ciz(&st->yp);
	} else {
		st->yp.surum++;
	}
	if (st->yp_mtx_var) pthread_mutex_unlock(&st->yp_mtx);
}

static void olcum_ve_uibc_kaydet(struct e3_durum *st, int kalici)
{
	long long akis_ms = (st->akis_bas_ms && st->akis_son_ms > st->akis_bas_ms)
			    ? (st->akis_son_ms - st->akis_bas_ms) : 0;
	const char *ok_yol = kalici ? st->olcum_kal_yol : NULL;
	const char *uk_yol = kalici ? st->uibc_kal_yol : NULL;
	if (st->kare_coz > 0 || st->ts.rtp_pkt > 0) {
		if (st->sunum_acik) pthread_mutex_lock(&st->sunum_mtx);
		st->olcum.lat_mgmt_destek = st->lat_mgmt_istendi;
		st->olcum.lat_mgmt_aktif = st->lat_mgmt_aktif;
		st->olcum.imlec_etkin = st->imlec.etkin ? 1 : 0;
		st->olcum.imlec_ort_ms = st->imlec_ciz_say
			? ((double)st->imlec_gec_top_us / 1000.0 / (double)st->imlec_ciz_say) : 0.0;
		struct kk_olcum kopya = st->olcum;
		unsigned long kc = st->kare_coz, kz = st->kare_ciz, kd = st->kare_dusen;
		if (st->sunum_acik) pthread_mutex_unlock(&st->sunum_mtx);
		kk_olcum_dosya_yaz(&kopya, st->sim_mod, st->iface,
				   st->olcum_run_yol, ok_yol,
				   st->akicilik ? "akici" : "hizli", st->perf.acik,
				   st->son_w, st->son_h, akis_ms, kc, kz, kd,
				   st->ts.rtp_pkt, st->ts.rtp_kayip,
				   st->idr_istek, st->idr_yanit_ok);
	}
	if (st->uibc.istendi || st->uibc.m4_ham[0] || st->yp_panel_tik > 0) {
		kk_uibc_ozet_yaz(&st->uibc, st->uibc_run_yol, uk_yol,
				 st->yp_panel_tik, akis_ms);
	}
}

/* --- 6-yuvali asenkron sunum (Hizli / Akici FIFO+vsync) + B3 imlec + D yan panel --- */
static void sunum_bosa_bekle(struct e3_durum *st)
{
	if (!st->sunum_acik)
		return;
	pthread_mutex_lock(&st->sunum_mtx);
	while (st->hazir_var || st->fifo_say > 0 || st->imlec_kirli || st->sunum_mesgul)
		pthread_cond_wait(&st->sunum_cv_bos, &st->sunum_mtx);
	pthread_mutex_unlock(&st->sunum_mtx);
}

static void *sunum_dongu(void *arg)
{
	struct e3_durum *st = (struct e3_durum *)arg;
	struct kk_imlec_goruntu im_yerel;

	memset(&im_yerel, 0, sizeof(im_yerel));
	if (st->gpu_aktif && kk_gpu_bagla(&st->gpu, 1) != 0) {
		printf("UYARI: GPU eglMakeCurrent basarisiz\n");
		fflush(stdout);
	}

	for (;;) {
		int video_var = 0, imlec_var = 0;
		int ciz_i = 0;
		long long im_t0 = 0;
		long long bekle_hedef_us = 0;

		pthread_mutex_lock(&st->sunum_mtx);
		for (;;) {
			if (st->sunum_dur && !st->hazir_var && st->fifo_say == 0 && !st->imlec_kirli)
				break;
			if (!st->akicilik) {
				if (st->hazir_var || st->imlec_kirli)
					break;
				pthread_cond_wait(&st->sunum_cv_hazir, &st->sunum_mtx);
			} else {
				/* G161-B4 Akici kipi: 3 karelik ondoldurma (~50 ms); underrun'da yeniden ondoldurma YOK */
				if (st->fifo_say > 0) {
					long long now_u = mono_us();
					if (st->fifo_ondoldur && !st->fifo_basladi && !st->sunum_dur && !st->dosya_mod &&
					    st->fifo_say < 3 && (now_u - st->fifo_ilk_us) < 80000LL) {
						struct timespec ts;
						clock_gettime(CLOCK_REALTIME, &ts);
						ts.tv_nsec += 10000000L;
						if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
						pthread_cond_timedwait(&st->sunum_cv_hazir, &st->sunum_mtx, &ts);
						continue;
					}
					st->fifo_ondoldur = 0;
					/* 30 fps tespiti: yalniz M4 muzakere edilen fps veya 500 ms gercek ortalama */
					int fps30 = (st->m4_fps > 0) ? (st->m4_fps <= 30)
								     : (st->son_500ms_fps > 0 && st->son_500ms_fps <= 36);
					if (!st->dosya_mod && fps30 && st->fifo_say <= 2 && st->son_sunum_us > 0) {
						long long hedef = st->son_sunum_us + 32000LL;
						if (now_u + 1500LL < hedef && (hedef - now_u) < 40000LL)
							bekle_hedef_us = hedef;
					}
					break;
				}
				if (st->imlec_kirli)
					break;
				if (st->fifo_basladi)
					st->olcum.underrun_say++;	/* G161-B4: say ama yeniden ondoldur=1 YAPMA */
				pthread_cond_wait(&st->sunum_cv_hazir, &st->sunum_mtx);
			}
		}
		if (!st->hazir_var && st->fifo_say == 0 && !st->imlec_kirli && st->sunum_dur) {
			pthread_mutex_unlock(&st->sunum_mtx);
			break;
		}
		if (!st->akicilik && st->hazir_var) {
			int tmp = st->idx_ciz;
			st->idx_ciz = st->idx_hazir;
			st->idx_hazir = tmp;
			st->hazir_var = 0;
			ciz_i = st->idx_ciz;
			video_var = 1;
		} else if (st->akicilik && st->fifo_say > 0) {
			st->idx_ciz = st->fifo[st->fifo_bas];
			st->fifo_bas = (st->fifo_bas + 1) % KK_FIFO_KAP;
			st->fifo_say--;
			ciz_i = st->idx_ciz;
			video_var = 1;
		}
		if (st->imlec.etkin) {
			if (st->imlec_kirli || im_yerel.surum != st->imlec_kopya.surum) {
				im_yerel = st->imlec_kopya;
				im_t0 = st->imlec_istek_us;
				imlec_var = st->imlec_kirli;
				st->imlec_kirli = 0;
			}
		} else {
			st->imlec_kirli = 0;
		}
		st->fb.olcek = st->olcek;
		st->gpu.olcek = st->olcek;
		st->fb.yatay = st->yatay;
		st->gpu.yatay = st->yatay;
		st->sunum_mesgul = 1;
		pthread_cond_broadcast(&st->sunum_cv_bos);
		pthread_mutex_unlock(&st->sunum_mtx);

		if (bekle_hedef_us > 0) {
			long long kal = bekle_hedef_us - mono_us();
			if (kal > 500LL && kal < 40000LL)
				usleep((useconds_t)kal);
		}

		if (video_var) {
			struct yuv_yuva *yv;
			struct kk_yuv_kare k;
			unsigned long long vbl_ek = 0;
			long long tv0, t0, t1, olc_ts;

			tv0 = mono_us();
			if (st->gpu_aktif) {
				/* G161-B4: onceki page_flip'i cizimden ONCE bekle -> Hizli kipinde latest-frame-wins */
				if (st->gpu.flip_bekliyor)
					kk_gpu_flip_bekle(&st->gpu, &vbl_ek);
				if (!st->akicilik) {
					pthread_mutex_lock(&st->sunum_mtx);
					if (st->hazir_var) {
						int tmp = st->idx_ciz;
						st->idx_ciz = st->idx_hazir;
						st->idx_hazir = tmp;
						st->hazir_var = 0;
						ciz_i = st->idx_ciz;
						st->kare_dusen++;
						st->olcum.lfw_atla_say++;
					}
					pthread_mutex_unlock(&st->sunum_mtx);
				}
				yv = &st->yuva[ciz_i];
				k.y = yv->y; k.u = yv->u; k.v = yv->v;
				k.sy = yv->sy; k.su = yv->su; k.sv = yv->sv;
				k.w = yv->w; k.h = yv->h; k.fmt = yv->fmt;

				t0 = mono_us();
				if (st->yp_mtx_var) pthread_mutex_lock(&st->yp_mtx);
				kk_gpu_ciz_imlecli_yp(&st->gpu, &k, st->imlec.etkin ? &im_yerel : NULL,
						      &st->yp, &vbl_ek);
				if (st->yp_mtx_var) pthread_mutex_unlock(&st->yp_mtx);
				t1 = mono_us();
			} else {
				kk_fb_vsync_bekle(&st->fb);
				if (!st->akicilik) {
					pthread_mutex_lock(&st->sunum_mtx);
					if (st->hazir_var) {
						int tmp = st->idx_ciz;
						st->idx_ciz = st->idx_hazir;
						st->idx_hazir = tmp;
						st->hazir_var = 0;
						ciz_i = st->idx_ciz;
						st->kare_dusen++;
						st->olcum.lfw_atla_say++;
					}
					pthread_mutex_unlock(&st->sunum_mtx);
				}
				yv = &st->yuva[ciz_i];
				k.y = yv->y; k.u = yv->u; k.v = yv->v;
				k.sy = yv->sy; k.su = yv->su; k.sv = yv->sv;
				k.w = yv->w; k.h = yv->h; k.fmt = yv->fmt;
				t0 = mono_us();
				kk_fb_ciz_imlecli(&st->fb, &k, st->imlec.etkin ? &im_yerel : NULL, &vbl_ek);
				t1 = mono_us();
			}
			unsigned long long ciz_du = (unsigned long long)(t1 - t0);
			unsigned long long vbl_du = (unsigned long long)(t0 - tv0);
			if (st->gpu_aktif && vbl_du < vbl_ek)
				vbl_du = vbl_ek;

			/* G161-B4: DRM page_flip cekirdek vblank zaman damgasi varsa gercek panel dt'sini olc */
			olc_ts = t1;
			if (st->gpu_aktif && st->gpu.son_flip_vbl_us > 0 &&
			    st->gpu.son_flip_vbl_us != st->son_vbl_ts_us) {
				olc_ts = st->gpu.son_flip_vbl_us;
				st->son_vbl_ts_us = olc_ts;
			}

			pthread_mutex_lock(&st->sunum_mtx);
			st->vbl_top_us += vbl_du;
			st->ciz_top_us += ciz_du;
			st->kare_ciz++;
			st->fifo_basladi = 1;
			st->son_sunum_us = t1;
			kk_olcum_ciz_ekle(&st->olcum, olc_ts, (uint32_t)ciz_du, (uint32_t)vbl_du);
			if (yv->t_rtp_us > 0 && t1 > yv->t_rtp_us)
				kk_olcum_e2e_ekle(&st->olcum, (uint32_t)(t1 - yv->t_rtp_us));
			kk_olcum_tampon_ekle(&st->olcum, (uint32_t)(st->akicilik ? st->fifo_say : st->hazir_var));
			unsigned long kc = st->kare_ciz;
			if (imlec_var && im_t0 > 0 && t1 >= im_t0) {
				st->imlec_ciz_say++;
				st->imlec_gec_top_us += (unsigned long long)(t1 - im_t0);
			}
			st->sunum_mesgul = 0;
			pthread_cond_broadcast(&st->sunum_cv_bos);
			pthread_mutex_unlock(&st->sunum_mtx);

			if (kc == 1) {
				printf("E3_ILK_KARE w=%d h=%d cozucu=%s gpu=%d(%s) drm=%d nbuf=%d olcek=%s akicilik=%s out=%ux%u\n",
				       yv->w, yv->h, st->dec.ad, st->gpu_aktif,
				       st->gpu_aktif ? st->gpu.renderer : "cpu",
				       st->gpu_aktif ? 1 : st->fb.drm_aktif,
				       st->gpu_aktif ? 2 : st->fb.drm_nbuf,
				       olcek_ad(st->olcek), st->akicilik ? "akici" : "hizli",
				       st->gpu_aktif ? st->gpu.out_w : st->fb.out_w,
				       st->gpu_aktif ? st->gpu.out_h : st->fb.out_h);
				fflush(stdout);
			}
			uyanik_tazele(st);
		} else if (imlec_var) {
			unsigned long long vbl_ek = 0;
			int ok = 0;
			if (st->gpu_aktif) {
				if (st->gpu.video_var) {
					if (st->yp_mtx_var) pthread_mutex_lock(&st->yp_mtx);
					kk_gpu_sahne_ciz_yp(&st->gpu, &im_yerel, &st->yp, &vbl_ek);
					if (st->yp_mtx_var) pthread_mutex_unlock(&st->yp_mtx);
					ok = 1;
				}
			} else {
				ok = kk_fb_imlec_guncelle(&st->fb, &im_yerel, &vbl_ek);
			}
			long long t1 = mono_us();

			pthread_mutex_lock(&st->sunum_mtx);
			if (ok) {
				st->imlec_ciz_say++;
				if (im_t0 > 0 && t1 >= im_t0)
					st->imlec_gec_top_us += (unsigned long long)(t1 - im_t0);
			}
			st->sunum_mesgul = 0;
			pthread_cond_broadcast(&st->sunum_cv_bos);
			pthread_mutex_unlock(&st->sunum_mtx);
		} else {
			pthread_mutex_lock(&st->sunum_mtx);
			st->sunum_mesgul = 0;
			pthread_cond_broadcast(&st->sunum_cv_bos);
			pthread_mutex_unlock(&st->sunum_mtx);
		}
	}
	if (st->gpu_aktif)
		kk_gpu_bagla(&st->gpu, 0);
	return NULL;
}

static void sunum_baslat(struct e3_durum *st)
{
	if (!st->fb_acik || st->sunum_acik)
		return;
	st->idx_yaz = 0;
	st->idx_hazir = 1;
	st->idx_ciz = 2;
	st->hazir_var = 0;
	st->fifo_bas = 0;
	st->fifo_say = 0;
	st->fifo_ondoldur = 1;
	st->fifo_basladi = 0;
	st->fifo_ilk_us = 0;
	st->fifo_son_gelis_us = 0;
	st->fps_pen_bas_us = 0;
	st->fps_pen_kare = 0;
	st->son_500ms_fps = 0;
	st->son_sunum_us = 0;
	st->son_vbl_ts_us = 0;
	st->imlec_kirli = 0;
	st->sunum_dur = 0;
	st->sunum_mesgul = 0;
	pthread_mutex_init(&st->sunum_mtx, NULL);
	pthread_cond_init(&st->sunum_cv_hazir, NULL);
	pthread_cond_init(&st->sunum_cv_bos, NULL);
	if (pthread_create(&st->sunum_th, NULL, sunum_dongu, st) == 0) {
		st->sunum_acik = 1;
	} else {
		pthread_cond_destroy(&st->sunum_cv_bos);
		pthread_cond_destroy(&st->sunum_cv_hazir);
		pthread_mutex_destroy(&st->sunum_mtx);
	}
}

static void sunum_durdur(struct e3_durum *st)
{
	if (!st->sunum_acik)
		return;
	pthread_mutex_lock(&st->sunum_mtx);
	st->sunum_dur = 1;
	pthread_cond_broadcast(&st->sunum_cv_hazir);
	pthread_cond_broadcast(&st->sunum_cv_bos);
	pthread_mutex_unlock(&st->sunum_mtx);
	pthread_join(st->sunum_th, NULL);
	pthread_cond_destroy(&st->sunum_cv_bos);
	pthread_cond_destroy(&st->sunum_cv_hazir);
	pthread_mutex_destroy(&st->sunum_mtx);
	st->sunum_acik = 0;
}

/* --- E3 kare geri cagrimi ve asenkron sunum (Hizli / Akici FIFO) --- */
static int fifo_bos_yuva_bul(const struct e3_durum *st)
{
	int kullan[KK_YUV_N];
	memset(kullan, 0, sizeof(kullan));
	if (st->idx_ciz >= 0 && st->idx_ciz < KK_YUV_N)
		kullan[st->idx_ciz] = 1;
	for (int i = 0; i < st->fifo_say; i++) {
		int s = st->fifo[(st->fifo_bas + i) % KK_FIFO_KAP];
		if (s >= 0 && s < KK_YUV_N)
			kullan[s] = 1;
	}
	for (int i = 0; i < KK_YUV_N; i++)
		if (!kullan[i])
			return i;
	return 0;
}

static void kare_yakala(const struct kk_yuv_kare *k, void *ctx)
{
	struct e3_durum *st = (struct e3_durum *)ctx;
	struct yuv_yuva *yv;
	size_t y_boy, uv_boy;
	int y, yaz_i;

	if (st->son_w > 0 && (k->w != st->son_w || k->h != st->son_h)) {
		printf("E3_COZUNURLUK_DEGIS eski=%dx%d yeni=%dx%d\n", st->son_w, st->son_h, k->w, k->h);
		fflush(stdout);
	}
	st->kare_coz++;
	st->son_w = k->w;
	st->son_h = k->h;
	if (st->arkaplan)
		return; /* G164-F3: arka planda goruntu cizilmez, RTSP canli kalir */
	if (!st->akis_bas_ms)
		st->akis_bas_ms = now_ms();
	st->akis_son_ms = now_ms();
	if (!st->fb_acik || !st->sunum_acik)
		return;
	if (!st->ekran_alinmis)
		ekran_al(st);

	pthread_mutex_lock(&st->sunum_mtx);
	int akici = st->akicilik;
	if (akici) {
		if (st->dosya_mod) {
			while (st->fifo_say >= KK_FIFO_KAP && !st->sunum_dur)
				pthread_cond_wait(&st->sunum_cv_bos, &st->sunum_mtx);
		}
		yaz_i = fifo_bos_yuva_bul(st);
	} else {
		yaz_i = st->idx_yaz;
	}
	pthread_mutex_unlock(&st->sunum_mtx);

	yv = &st->yuva[yaz_i];
	y_boy = (size_t)k->w * (size_t)k->h;
	uv_boy = (k->fmt == KK_FMT_NV12) ? ((size_t)k->w * (size_t)((k->h + 1) / 2))
					 : ((size_t)((k->w + 1) / 2) * (size_t)((k->h + 1) / 2));
	if (y_boy > yv->y_kap) {
		uint8_t *p = (uint8_t *)realloc(yv->y, y_boy);
		if (!p) return;
		yv->y = p;
		yv->y_kap = y_boy;
	}
	if (uv_boy > yv->uv_kap) {
		uint8_t *pu = (uint8_t *)realloc(yv->u, uv_boy);
		uint8_t *pv = (uint8_t *)realloc(yv->v, uv_boy);
		if (!pu || !pv) return;
		yv->u = pu;
		yv->v = pv;
		yv->uv_kap = uv_boy;
	}

	for (y = 0; y < k->h; y++)
		memcpy(yv->y + (size_t)y * (size_t)k->w, k->y + (size_t)y * (size_t)k->sy, (size_t)k->w);
	if (k->fmt == KK_FMT_I420) {
		int cw = (k->w + 1) / 2, ch = (k->h + 1) / 2;
		for (y = 0; y < ch; y++) {
			memcpy(yv->u + (size_t)y * (size_t)cw, k->u + (size_t)y * (size_t)k->su, (size_t)cw);
			memcpy(yv->v + (size_t)y * (size_t)cw, k->v + (size_t)y * (size_t)k->sv, (size_t)cw);
		}
		yv->sy = k->w; yv->su = cw; yv->sv = cw;
	} else {
		int ch = (k->h + 1) / 2;
		for (y = 0; y < ch; y++)
			memcpy(yv->u + (size_t)y * (size_t)k->w, k->u + (size_t)y * (size_t)k->su, (size_t)k->w);
		yv->sy = k->w; yv->su = k->w; yv->sv = 0;
	}
	yv->w = k->w; yv->h = k->h; yv->fmt = k->fmt;
	if (st->coz_ts_say > 0) {
		yv->t_rtp_us = st->coz_ts_q[st->coz_ts_bas];
		st->coz_ts_bas = (st->coz_ts_bas + 1) % 16;
		st->coz_ts_say--;
	} else {
		yv->t_rtp_us = 0;
	}

	long long now_u = mono_us();
	pthread_mutex_lock(&st->sunum_mtx);
	/* G161-B4: 500 ms pencereyle gercek kaynak fps ortalamasi */
	if (st->fps_pen_bas_us == 0) {
		st->fps_pen_bas_us = now_u;
		st->fps_pen_kare = 1u;
	} else {
		st->fps_pen_kare++;
		long long pen_du = now_u - st->fps_pen_bas_us;
		if (pen_du >= 500000LL) {
			st->son_500ms_fps = (int)((long long)st->fps_pen_kare * 1000000LL / pen_du);
			st->fps_pen_bas_us = now_u;
			st->fps_pen_kare = 0u;
		}
	}
	if (st->akicilik) {
		st->fifo_son_gelis_us = now_u;
		if (st->fifo_say == 0)
			st->fifo_ilk_us = now_u;
		if (st->fifo_say >= KK_FIFO_KAP) {
			/* Tampon doldu: en eskiyi at */
			st->fifo_bas = (st->fifo_bas + 1) % KK_FIFO_KAP;
			st->fifo_say--;
			st->kare_dusen++;
		}
		st->fifo[(st->fifo_bas + st->fifo_say) % KK_FIFO_KAP] = yaz_i;
		st->fifo_say++;
		pthread_cond_signal(&st->sunum_cv_hazir);
	} else {
		if (st->dosya_mod) {
			while (st->hazir_var && !st->sunum_dur)
				pthread_cond_wait(&st->sunum_cv_bos, &st->sunum_mtx);
		} else if (st->hazir_var) {
			st->kare_dusen++;
		}
		int tmp = st->idx_yaz;
		st->idx_yaz = st->idx_hazir;
		st->idx_hazir = tmp;
		st->hazir_var = 1;
		pthread_cond_signal(&st->sunum_cv_hazir);
	}
	pthread_mutex_unlock(&st->sunum_mtx);
}

static void rtsp_idr_iste(struct e3_durum *st, const char *neden);

static void idr_talep_isaretle(struct e3_durum *st, const char *neden)
{
	if (!st->idr_acik)
		return;
	if (!st->boru_acik) {
		rtsp_idr_iste(st, neden);
		return;
	}
	pthread_mutex_lock(&st->rtp_mtx);
	if (!st->idr_istek_bayrak) {
		st->idr_istek_bayrak = 1;
		snprintf(st->idr_istek_neden, sizeof(st->idr_istek_neden), "%s", neden ? neden : "hata");
	}
	pthread_mutex_unlock(&st->rtp_mtx);
}

static void au_geldi(const uint8_t *au, size_t len, void *ctx)
{
	struct e3_durum *st = (struct e3_durum *)ctx;
	unsigned long eh = st->dec.coz_hata;

	/* G162-A2 + G163-D: Hizli kipinde 720p->1 thread (0 kare gecikme), 1080p->en cok 2 thread (<=1 kare);
	 * Akici kipinde st->threads (4) korunur. Cozunurluk/akicilik degisirse yeniden kurulur. */
	if (st->dec.tip == 1) {
		int ak = __atomic_load_n(&st->akicilik, __ATOMIC_RELAXED);
		int bil_h = (st->son_h > 0) ? st->son_h : (st->m4_sec_h > 0 ? st->m4_sec_h : 0);
		if (!st->dilim_bakildi || (bil_h > 0 && (bil_h > 720) != (st->coz_yapilandir_h > 720)) ||
		    ak != st->coz_yapilandir_ak) {
			int dilim = kk_h264_au_dilim_say(au, len);
			if (dilim > 0) {
				int hedef_th = st->threads;
				int hedef_frame = (st->thread_tip_tercih == 2) ? 1 :
						  (st->thread_tip_tercih == 1) ? 0 :
						  (dilim == 1 ? 1 : 0);
				if (!ak) {
					/* G186-E2 Hizli kip: 0 kare cozucu tamponu (slice + low_delay); 1080p'de bile frame-threading kapali */
					hedef_frame = 0;
					if (bil_h > 720 && dilim > 1) {
						if (hedef_th > 2) hedef_th = 2;
					} else {
						hedef_th = 1;
					}
				}
				if (hedef_th <= 1)
					hedef_frame = 0;
				st->dilim_bakildi = 1;
				st->coz_yapilandir_h = bil_h;
				st->coz_yapilandir_ak = ak;
				if (hedef_frame != st->dec.thread_tip || hedef_th != st->dec.threads) {
					if (kk_h264_yeniden_kur_kip(&st->dec, hedef_frame, hedef_th) == 0) {
						st->coz_ts_bas = 0;
						st->coz_ts_say = 0;
						printf("E3_COZ_TIP dilim=%d tip=%s threads=%d akicilik=%s h=%d\n",
						       dilim, hedef_frame ? "frame" : "slice", hedef_th,
						       ak ? "akici" : "hizli", bil_h);
						fflush(stdout);
					}
				} else {
					printf("E3_COZ_TIP dilim=%d tip=%s threads=%d akicilik=%s h=%d\n",
					       dilim, hedef_frame ? "frame" : "slice", hedef_th,
					       ak ? "akici" : "hizli", bil_h);
					fflush(stdout);
				}
			}
		}
	}

	/* G163-D: Bu AU'nun ilk RTP varis zamanini boru hatti FIFO'suna it */
	{
		long long tr = st->au_rtp_us ? st->au_rtp_us : mono_us();
		st->au_rtp_us = 0;
		if (st->coz_ts_say >= 16) {
			st->coz_ts_bas = (st->coz_ts_bas + 1) % 16;
			st->coz_ts_say--;
		}
		st->coz_ts_q[(st->coz_ts_bas + st->coz_ts_say) % 16] = tr;
		st->coz_ts_say++;
	}

	long long t0 = mono_us();
	kk_h264_coz(&st->dec, au, len, kare_yakala, st);
	unsigned long long du = (unsigned long long)(mono_us() - t0);
	st->coz_top_us += du;
	if (st->sunum_acik) pthread_mutex_lock(&st->sunum_mtx);
	kk_olcum_coz_ekle(&st->olcum, (uint32_t)du);
	if (st->sunum_acik) pthread_mutex_unlock(&st->sunum_mtx);
	if (st->dec.coz_hata > eh)
		idr_talep_isaretle(st, "coz_hata");
}

/* --- mDNS --- */
static int mdns_hiz_izinli(struct e3_durum *st)
{
	long long now = now_ms();
	int i, say = 0;
	for (i = 0; i < 2; i++)
		if (st->mdns_ts[i] && now >= st->mdns_ts[i] && now - st->mdns_ts[i] < 1000)
			say++;
	if (say >= 2)
		return 0;
	st->mdns_ts[st->mdns_ts_i++ % 2u] = now;
	return 1;
}

static int mdns_gonder_mcast(struct e3_durum *st, unsigned ttl, int tam_servis,
			     const struct sockaddr_in *sim_hedef)
{
	static const unsigned char MDNS_MAC[6] = { 0x01, 0x00, 0x5e, 0x00, 0x00, 0xfb };
	unsigned char pkt[KK_MICE_MDNS_IP_MAX];
	unsigned len;

	if (st->sim_mod) {
		unsigned dlen = kk_mice_mdns_dns_uret(pkt, sizeof(pkt), st->wlan_ip, ttl, tam_servis);
		if (!dlen || !sim_hedef) return -1;
		return sendto(st->mdns_fd, pkt, dlen, 0,
			      (const struct sockaddr *)sim_hedef, sizeof(*sim_hedef)) == (ssize_t)dlen ? 0 : -1;
	}
	len = kk_mice_mdns_ipv4_uret(pkt, sizeof(pkt), st->wlan_ip, ttl, tam_servis);
	if (!len) return -1;
	struct sockaddr_ll sll;
	memset(&sll, 0, sizeof(sll));
	sll.sll_family = AF_PACKET;
	sll.sll_protocol = htons(ETH_P_IP);
	sll.sll_ifindex = st->ifidx;
	sll.sll_halen = 6;
	memcpy(sll.sll_addr, MDNS_MAC, 6);
	return sendto(st->mdns_fd, pkt, len, 0, (struct sockaddr *)&sll, sizeof(sll)) == (ssize_t)len ? 0 : -1;
}

static int mdns_gonder_unicast(struct e3_durum *st, const struct sockaddr_in *hedef,
			       unsigned ttl, int tam_servis)
{
	unsigned char dns[KK_MICE_MDNS_IP_MAX];
	unsigned dlen = kk_mice_mdns_dns_uret(dns, sizeof(dns), st->wlan_ip, ttl, tam_servis);
	int fd = st->sim_mod ? st->mdns_fd : st->unicast_fd;
	if (!dlen || fd < 0) return -1;
	return sendto(fd, dns, dlen, 0, (const struct sockaddr *)hedef, sizeof(*hedef)) == (ssize_t)dlen ? 0 : -1;
}

static void mdns_dns_isle(struct e3_durum *st, const unsigned char *dns, unsigned dlen,
			  const struct sockaddr_in *kaynak)
{
	unsigned flags, qd, pos = 12u, i;
	int eslesti_servis = 0, eslesti_host = 0, qu_istek = 0;

	if (dlen < 12u) return;
	flags = kk_mdns_be16(dns + 2);
	if (flags & 0x8000u) return;
	qd = kk_mdns_be16(dns + 4);
	if (qd == 0 || qd > 16u) return;

	for (i = 0; i < qd; i++) {
		char ad[64];
		unsigned qtype, qclass;
		if (kk_mice_dns_ad_oku(dns, dlen, &pos, ad, sizeof(ad)) < 0) return;
		if (pos + 4u > dlen) return;
		qtype = kk_mdns_be16(dns + pos);
		qclass = kk_mdns_be16(dns + pos + 2);
		pos += 4u;
		if ((qclass & 0x7fffu) != 1u && (qclass & 0x7fffu) != 255u) continue;
		if (kk_mdns_ad_esit(ad, KK_MICE_MDNS_SVC) && (qtype == 12u || qtype == 255u)) {
			eslesti_servis = 1;
			if (qclass & 0x8000u) qu_istek = 1;
		} else if (kk_mdns_ad_esit(ad, KK_MICE_MDNS_INST) &&
			   (qtype == 33u || qtype == 16u || qtype == 255u)) {
			eslesti_servis = 1;
			if (qclass & 0x8000u) qu_istek = 1;
		} else if (kk_mdns_ad_esit(ad, KK_MICE_MDNS_HOST) && (qtype == 1u || qtype == 255u)) {
			eslesti_host = 1;
			if (qclass & 0x8000u) qu_istek = 1;
		}
	}
	if (!eslesti_servis && !eslesti_host) return;
	st->mdns_rx_sorgu++;
	if (!mdns_hiz_izinli(st)) return;

	int tam = eslesti_servis ? 1 : 0;
	int rc;
	if (qu_istek && kaynak)
		rc = mdns_gonder_unicast(st, kaynak, 120u, tam);
	else
		rc = mdns_gonder_mcast(st, 120u, tam, kaynak);
	if (rc == 0) {
		st->mdns_tx_yanit++;
		printf("MDNS_OLAY yanit=%s tam=%d\n", (qu_istek && kaynak) ? "ucast" : "mcast", tam);
		fflush(stdout);
	}
}

static void mdns_oku(struct e3_durum *st)
{
	unsigned char buf[1600];
	if (st->sim_mod) {
		struct sockaddr_in cli;
		socklen_t cl = sizeof(cli);
		ssize_t r = recvfrom(st->mdns_fd, buf, sizeof(buf), 0, (struct sockaddr *)&cli, &cl);
		if (r >= 12) mdns_dns_isle(st, buf, (unsigned)r, &cli);
		return;
	}
	struct sockaddr_ll sll;
	socklen_t sl = sizeof(sll);
	ssize_t r = recvfrom(st->mdns_fd, buf, sizeof(buf), 0, (struct sockaddr *)&sll, &sl);
	if (r < 40 || sll.sll_pkttype == PACKET_OUTGOING) return;
	if ((buf[0] >> 4) != 4u) return;
	unsigned ihl = (buf[0] & 0x0fu) * 4u;
	if (ihl < 20u || (unsigned)r < ihl + 20u || buf[9] != 17u) return;
	if (memcmp(buf + 12, st->wlan_ip, 4) == 0) return;
	unsigned sport = kk_mdns_be16(buf + ihl);
	unsigned dport = kk_mdns_be16(buf + ihl + 2);
	unsigned ulen = kk_mdns_be16(buf + ihl + 4);
	if (dport != KK_MICE_MDNS_PORT || ulen < 20u || ihl + ulen > (unsigned)r) return;

	struct sockaddr_in src;
	memset(&src, 0, sizeof(src));
	src.sin_family = AF_INET;
	memcpy(&src.sin_addr, buf + 12, 4);
	src.sin_port = htons((uint16_t)sport);
	mdns_dns_isle(st, buf + ihl + 8u, ulen - 8u, &src);
}

/* --- E: UIBC (WFD v1.1 GENERIC + HIDC dokunmatik geri kanali) --- */
static void uibc_evleri_kapat(struct e3_durum *st)
{
	for (int i = 0; i < 4; i++) {
		if (st->uibc_evs[i] >= 0) {
			close(st->uibc_evs[i]);
			st->uibc_evs[i] = -1;
		}
		st->uibc_ev_ad[i][0] = '\0';
	}
	if (st->uibc.ev_fd >= 0) {
		close(st->uibc.ev_fd);
		st->uibc.ev_fd = -1;
	}
}

static void uibc_baglanti_kapat(struct e3_durum *st)
{
	if (st->uibc.tcp_fd >= 0) {
		close(st->uibc.tcp_fd);
		st->uibc.tcp_fd = -1;
	}
	if (!st->ekran_alinmis)
		uibc_evleri_kapat(st);
	st->uibc.etkin = 0;
	st->uibc.baglaniyor = 0;
	st->uibc.hidc_desc_gitti = 0;
	st->uibc.hidc_kbd_desc_gitti = 0;
	st->uibc.hidc_mouse_desc_gitti = 0;
	yp_tazele(st, 1);
}

static void uibc_kapat(struct e3_durum *st)
{
	uibc_baglanti_kapat(st);
	kk_uibc_sifirla(&st->uibc);
}

static int uibc_ev_tara(struct e3_durum *st)
{
	int acik = 0;

	if (st->dokun_dev && st->dokun_dev[0]) {
		if (st->uibc_evs[0] < 0) {
			int fd = open(st->dokun_dev, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
			if (fd >= 0) {
				st->uibc_evs[0] = fd;
				snprintf(st->uibc_ev_ad[0], sizeof(st->uibc_ev_ad[0]), "custom");
			}
		}
		return st->uibc_evs[0] >= 0 ? 1 : 0;
	}

	DIR *d = opendir("/sys/class/input");
	if (!d)
		return 0;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (strncmp(de->d_name, "event", 5) != 0)
			continue;
		char npath[128], nbuf[64], dpath[64];
		snprintf(npath, sizeof(npath), "/sys/class/input/%.20s/device/name", de->d_name);
		FILE *fp = fopen(npath, "r");
		if (!fp)
			continue;
		nbuf[0] = '\0';
		if (fgets(nbuf, sizeof(nbuf), fp)) {
			size_t l = strlen(nbuf);
			while (l > 0 && (nbuf[l - 1] == '\n' || nbuf[l - 1] == '\r'))
				nbuf[--l] = '\0';
		}
		fclose(fp);
		if (strcmp(nbuf, "kk-nvt-dokun") != 0 && strcmp(nbuf, "kk-dokun-taklit") != 0)
			continue;
		int zaten = 0, bos = -1;
		for (int i = 0; i < 4; i++) {
			if (st->uibc_evs[i] >= 0 && strcmp(st->uibc_ev_ad[i], de->d_name) == 0)
				zaten = 1;
			else if (st->uibc_evs[i] < 0 && bos < 0)
				bos = i;
		}
		if (zaten || bos < 0)
			continue;
		snprintf(dpath, sizeof(dpath), "/dev/input/%.20s", de->d_name);
		int fd = open(dpath, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0) {
			st->uibc_evs[bos] = fd;
			snprintf(st->uibc_ev_ad[bos], sizeof(st->uibc_ev_ad[bos]), "%.20s", de->d_name);
			printf("UIBC_EV acildi=%s ad=%s\n", de->d_name, nbuf);
			fflush(stdout);
		}
	}
	closedir(d);
	for (int i = 0; i < 4; i++)
		if (st->uibc_evs[i] >= 0)
			acik++;
	return acik;
}

static int uibc_tx_gonder(const uint8_t *pkt, size_t len, void *ctx)
{
	struct e3_durum *st = (struct e3_durum *)ctx;

	if (st->uibc.tcp_fd < 0 || st->uibc.baglaniyor)
		return -1;
	return tam_yaz(st->uibc.tcp_fd, pkt, len);
}

static int uibc_baslat(struct e3_durum *st)
{
	struct sockaddr_in sa;
	int fd, evn;

	if (!st->uibc.istendi || !st->uibc.etkin || !st->uibc.port || !st->peer_ip_var)
		return 0;
	if (st->uibc.tcp_fd >= 0)
		return 0;

	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) return -1;
	nb_yap(fd);
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr = st->peer_ip;
	sa.sin_port = htons((uint16_t)st->uibc.port);
	int r = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
	if (r < 0 && errno != EINPROGRESS) {
		close(fd);
		return -1;
	}
	st->uibc.tcp_fd = fd;
	st->uibc.baglaniyor = (r < 0) ? 1 : 0;
	st->uibc.hidc_desc_gitti = 0;

	evn = uibc_ev_tara(st);
	st->uibc_son_tara_ms = now_ms();
	printf("UIBC_OLAY baglan port=%u mt=%d hidc=%d ev=%d\n",
	       st->uibc.port, st->uibc.multitouch, st->uibc.hidc, evn);
	if (!st->uibc.baglaniyor && st->uibc.hidc) {
		int dr = kk_uibc_hidc_desc_gonder(&st->uibc, uibc_tx_gonder, st);
		printf("UIBC_OLAY hidc_desc=%d kbd_desc=%d\n", dr, st->uibc.hidc_kbd_desc_gitti);
	}
	yp_tazele(st, 1);
	olcum_ve_uibc_kaydet(st, 0);
	fflush(stdout);
	return 0;
}

static void yp_dugme_calistir(struct e3_durum *st, int dugme)
{
	if (dugme < 0 || dugme >= KK_YP_DUGME_N)
		return;
	st->yp_panel_tik++;
	if (dugme == KK_YP_ANAEKRAN) {
		printf("YP_DUGME anaekran\n");
		fflush(stdout);
		arkaplan_gec(st, 0);
		return;
	}
	if (dugme == KK_YP_KES) {
		printf("YP_DUGME kes\n");
		fflush(stdout);
		if (st->rtsp_fd >= 0 && st->rtsp_akis)
			rtsp_teardown_gonder(st);
		else
			rtsp_kapat(st);
		mice_istemci_kapat(st);
		return;
	}
	if (!st->uibc.etkin || st->uibc.tcp_fd < 0 || st->uibc.baglaniyor)
		return;
	int rc = -1;
	if (dugme == KK_YP_WIN)
		rc = kk_uibc_klavye_tus(&st->uibc, 0x08u, 0x00u, 0x005bu, 0x0000u, uibc_tx_gonder, st);
	else if (dugme == KK_YP_ALTTAB)
		rc = kk_uibc_klavye_tus(&st->uibc, 0x04u, 0x2bu, 0x0009u, 0x0000u, uibc_tx_gonder, st);
	else if (dugme == KK_YP_KOPYA)
		rc = kk_uibc_klavye_tus(&st->uibc, 0x01u, 0x06u, 0x0003u, 0x0000u, uibc_tx_gonder, st);
	else if (dugme == KK_YP_YAPIS)
		rc = kk_uibc_klavye_tus(&st->uibc, 0x01u, 0x19u, 0x0016u, 0x0000u, uibc_tx_gonder, st);
	else if (dugme == KK_YP_KLAVYE)
		rc = kk_uibc_klavye_tus(&st->uibc, 0x09u, 0x12u, 0x006fu, 0x0000u, uibc_tx_gonder, st);
	printf("YP_DUGME id=%d rc=%d tx_key=%lu\n", dugme, rc, st->uibc.tx_key);
	fflush(stdout);
}

static void komut_dosya_denetle(struct e3_durum *st)
{
	char buf[256];
	int fd;
	ssize_t n;

	/* 1) /run/kk-mice/komut: "onplan" veya "kes" */
	fd = open(komut_dosya_yol(), O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		n = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		unlink(komut_dosya_yol());
		if (n > 0) {
			buf[n] = '\0';
			while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
				buf[--n] = '\0';
			if (!strcmp(buf, "onplan")) {
				arkaplan_don(st);
			} else if (!strcmp(buf, "kes")) {
				printf("E3_KOMUT kes\n");
				fflush(stdout);
				if (st->rtsp_fd >= 0 && st->rtsp_akis)
					rtsp_teardown_gonder(st);
				else
					rtsp_kapat(st);
				mice_istemci_kapat(st);
				return;
			}
		}
	}

	/* 2) /run/kk-mice/uibc-tus: arka/on planda Makro tus/medya/fare komutlarini canli UIBC'den gonder */
	fd = open(uibc_tus_dosya_yol(), O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		n = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		unlink(uibc_tus_dosya_yol());
		if (n > 0 && st->uibc.etkin && st->uibc.tcp_fd >= 0 && !st->uibc.baglaniyor) {
			buf[n] = '\0';
			char *p = buf;
			while (*p) {
				while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
				if (!*p) break;
				if (strncmp(p, "medya ", 6) == 0) {
					char *e1 = NULL;
					unsigned long usg = strtoul(p + 6, &e1, 0);
					if (e1 != p + 6 && usg > 0) {
						int rc = kk_uibc_medya_tus(&st->uibc, (uint16_t)(usg & 0xffffu),
									   uibc_tx_gonder, st);
						printf("UIBC_MEDYA usage=0x%04lx rc=%d\n", usg & 0xfffful, rc);
						fflush(stdout);
					}
				} else if (strncmp(p, "fare ", 5) == 0) {
					int dx = 0, dy = 0, btn = 0, wh = 0;
					if (sscanf(p + 5, "%d %d %d %d", &dx, &dy, &btn, &wh) >= 3) {
						int rc = kk_uibc_fare_goreli(&st->uibc, dx, dy,
									     (uint8_t)(btn & 0x07), wh,
									     uibc_tx_gonder, st);
						printf("UIBC_FARE dx=%d dy=%d btn=%d wh=%d rc=%d\n",
						       dx, dy, btn, wh, rc);
						fflush(stdout);
					}
				} else {
					char *e1 = NULL, *e2 = NULL;
					unsigned long mod = strtoul(p, &e1, 0);
					if (e1 == p) break;
					unsigned long hid = strtoul(e1, &e2, 0);
					if (e2 == e1) break;
					int rc = kk_uibc_klavye_tus(&st->uibc, (uint8_t)(mod & 0xffu),
								    (uint8_t)(hid & 0xffu), 0u, 0u,
								    uibc_tx_gonder, st);
					printf("UIBC_MAKRO mod=0x%02lx hid=0x%02lx rc=%d\n",
					       mod & 0xfful, hid & 0xfful, rc);
					fflush(stdout);
				}
				while (*p && *p != '\n') p++;
			}
		}
	}
}

static void uibc_ev_oku_idx(struct e3_durum *st, int idx)
{
	struct input_event evs[64];
	ssize_t r;

	/* G186-D4: Arka plandayken ham dokunma olayi asla UIBC'ye gitmez (yalniz uibc-tus makrolari). */
	if (st->arkaplan || idx < 0 || idx >= 4 || st->uibc_evs[idx] < 0)
		return;
	int vw = st->son_w > 0 ? st->son_w : 1280;
	int vh = st->son_h > 0 ? st->son_h : 720;
	uint32_t ox = 0u, oy = st->yatay ? 196u : 852u;
	uint32_t ow = 1080u, oh = st->yatay ? 1920u : 607u;
	uint32_t sx0 = 0u, sy0 = 0u, scw = (uint32_t)vw, sch = (uint32_t)vh;
	if (st->fb_acik) {
		if (st->sunum_acik) pthread_mutex_lock(&st->sunum_mtx);
		if (st->gpu_aktif && st->gpu.out_w && st->gpu.out_h) {
			ox = st->gpu.ox; oy = st->gpu.oy;
			ow = st->gpu.out_w; oh = st->gpu.out_h;
			sx0 = st->gpu.src_x0; sy0 = st->gpu.src_y0;
			scw = st->gpu.src_cw; sch = st->gpu.src_ch;
		} else if (!st->gpu_aktif && st->fb.out_w && st->fb.out_h) {
			ox = st->fb.ox; oy = st->fb.oy;
			ow = st->fb.out_w; oh = st->fb.out_h;
			sx0 = st->fb.src_x0; sy0 = st->fb.src_y0;
			scw = st->fb.src_cw; sch = st->fb.src_ch;
		}
		if (st->sunum_acik) pthread_mutex_unlock(&st->sunum_mtx);
	}
	int yp_var = (st->olcek == KK_OLCEK_SIGDIR && st->yanpanel_acik && st->yatay != 0 && oy >= 100u) ? 1 : 0;
	int uibc_canli = (st->uibc.etkin && st->uibc.tcp_fd >= 0 && !st->uibc.baglaniyor) ? 1 : 0;

	for (;;) {
		r = read(st->uibc_evs[idx], evs, sizeof(evs));
		if (r > 0) {
			size_t n = (size_t)r / sizeof(struct input_event);
			for (size_t i = 0; i < n; i++) {
				const struct input_event *e = &evs[i];
				long long now = now_ms();
				int sag_gecici = (!yp_var && st->yatay != 0 && st->yp_gecici_son_ms > now) ? 1 : 0;
				int kart_acik = (st->yp.kart_tip != KK_YP_KART_YOK) ? 1 : 0;

				/* G159-D + G164-F: Yan panel, Pil/Wi-Fi kucuk karti ve 5 sn sag kaydirma takibi */
				if (st->yatay != 0) {
					if (e->type == EV_ABS && e->code == ABS_MT_TRACKING_ID && st->uibc.aktif_slot == 0) {
						int yeni_ak = (e->value >= 0) ? 1 : 0;
						if (st->yp_slot_aktif && !yeni_ak) {
							if (st->yp_slot_kart) {
								int ke = kk_yp_kart_dokun_test(st->yp_slot_x, st->yp_slot_y, st->yatay, st->yp.kart_tip);
								st->yp_slot_aktif = 0;
								st->yp_slot_kart = 0;
								st->yp_slot_yan = 0;
								if (ke == KK_YP_KE_DIS) {
									st->yp.kart_tip = KK_YP_KART_YOK;
									st->yp.sarj_onay_kip = -1;
									st->yp_kart_son_ms = 0;
									st->yp_sarj_onay_son_ms = 0;
									yp_tazele(st, 1);
								} else if (ke == KK_YP_KE_SUNUCU || ke == KK_YP_KE_MOBIL) {
									int hedef = (ke == KK_YP_KE_MOBIL) ? 1 : 0;
									if (st->yp.sarj_kip == hedef) {
										st->yp.sarj_onay_kip = -1;
										st->yp_sarj_onay_son_ms = 0;
										st->yp_kart_son_ms = now + 8000;
									} else if (st->yp.sarj_onay_kip == hedef && now < st->yp_sarj_onay_son_ms) {
										sarj_kip_uygula(hedef);
										st->yp.sarj_kip = hedef;
										st->yp.sarj_onay_kip = -1;
										st->yp_sarj_onay_son_ms = 0;
										st->yp_kart_son_ms = now + 8000;
									} else {
										st->yp.sarj_onay_kip = hedef;
										st->yp_sarj_onay_son_ms = now + 10000;
										st->yp_kart_son_ms = now + 12000;
									}
									yp_tazele(st, 1);
								} else if (ke == KK_YP_KE_WIFI_DEG) {
									arkaplan_gec(st, 1);
									return;
								} else {
									st->yp_kart_son_ms = now + 8000;
								}
								continue;
							}
							if (st->yp_slot_yan) {
								int dugme = st->yp_slot_dugme;
								int sk = st->yp_slot_sol_kutu;
								st->yp_slot_aktif = 0;
								st->yp_slot_yan = 0;
								st->yp_slot_dugme = -1;
								st->yp_slot_sol_kutu = -1;
								st->yp_kaydir_aktif = 0;
								if (st->yp.basili_dugme >= 0) {
									st->yp.basili_dugme = -1;
									yp_tazele(st, 1);
								}
								if (dugme >= 0) {
									if (sag_gecici) st->yp_gecici_son_ms = now + 5000;
									yp_dugme_calistir(st, dugme);
									if (dugme == KK_YP_KES || dugme == KK_YP_ANAEKRAN)
										return;
								} else if (sk == 1 || sk == 2) {
									int yeni_k = (sk == 1) ? KK_YP_KART_PIL : KK_YP_KART_WIFI;
									if (st->yp.kart_tip == yeni_k) {
										st->yp.kart_tip = KK_YP_KART_YOK;
										st->yp_kart_son_ms = 0;
									} else {
										st->yp.kart_tip = yeni_k;
										st->yp.sarj_onay_kip = -1;
										st->yp_sarj_onay_son_ms = 0;
										st->yp_kart_son_ms = now + 8000;
										if (yeni_k == KK_YP_KART_WIFI && !st->sim_mod)
											wifi_ssid_oku_ekran(st->iface, st->yp.wifi_ssid, sizeof(st->yp.wifi_ssid));
									}
									yp_tazele(st, 1);
								}
								continue;
							}
						}
						st->yp_slot_aktif = yeni_ak;
						if (!yeni_ak) {
							st->yp_slot_yan = 0;
							st->yp_slot_kart = 0;
							st->yp_slot_dugme = -1;
							st->yp_slot_sol_kutu = -1;
							st->yp_kaydir_aktif = 0;
						}
					} else if (e->type == EV_ABS && e->code == ABS_MT_POSITION_X && st->uibc.aktif_slot == 0) {
						st->yp_slot_x = e->value;
					} else if (e->type == EV_ABS && e->code == ABS_MT_POSITION_Y && st->uibc.aktif_slot == 0) {
						st->yp_slot_y = e->value;
					} else if (e->type == EV_SYN && e->code == SYN_REPORT && st->yp_slot_aktif) {
						if (kart_acik) {
							st->yp_slot_kart = 1;
							st->yp_slot_yan = 1;
							continue;
						}
						if (yp_var || sag_gecici) {
							int dg = -1, sk = -1;
							if (kk_yp_dokun_test_ex(st->yp_slot_x, st->yp_slot_y, st->yatay, oy, oh,
										sag_gecici ? 1 : 0, &dg, &sk)) {
								st->yp_slot_yan = 1;
								st->yp_slot_dugme = dg;
								st->yp_slot_sol_kutu = sk;
								if (dg != st->yp.basili_dugme) {
									st->yp.basili_dugme = dg;
									yp_tazele(st, 1);
								}
								continue;
							}
						} else if (!yp_var) {
							/* G164-F2: Yan paneller kapaliyken sag kenardan ice kaydirma -> 5 sn sag bant */
							int ux = 0, uy = 0;
							kk_yp_fiz_to_kullanici(st->yp_slot_x, st->yp_slot_y, st->yatay, &ux, &uy);
							if (!st->yp_kaydir_aktif && ux >= 2240) {
								st->yp_kaydir_aktif = 1;
								st->yp_kaydir_bas_ux = ux;
							} else if (st->yp_kaydir_aktif && (st->yp_kaydir_bas_ux - ux) >= 80) {
								st->yp_kaydir_aktif = 0;
								st->yp_slot_yan = 1;
								st->yp_slot_dugme = -1;
								st->yp_gecici_son_ms = now + 5000;
								yp_tazele(st, 1);
								continue;
							}
						}
					}
					if (st->yp_slot_yan || st->yp_slot_kart)
						continue;
				}
				if (uibc_canli)
					kk_uibc_ev_besle_bolge(&st->uibc, e, st->yatay, ox, oy, ow, oh,
							       sx0, sy0, scw, sch, vw, vh, uibc_tx_gonder, st);
			}
			continue;
		}
		if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
			break;
		/* Aygıt kapandı (kk-dokun-taklit bitti): takılı parmak varsa temizle */
		close(st->uibc_evs[idx]);
		st->uibc_evs[idx] = -1;
		st->uibc_ev_ad[idx][0] = '\0';
		if (uibc_canli) {
			struct input_event up_evs[3];
			memset(up_evs, 0, sizeof(up_evs));
			up_evs[0].type = EV_ABS; up_evs[0].code = ABS_MT_SLOT; up_evs[0].value = 0;
			up_evs[1].type = EV_ABS; up_evs[1].code = ABS_MT_TRACKING_ID; up_evs[1].value = -1;
			up_evs[2].type = EV_SYN; up_evs[2].code = SYN_REPORT; up_evs[2].value = 0;
			for (int s = 0; s < KK_UIBC_MAX_SLOT; s++) {
				if (st->uibc.sl[s].aktif || st->uibc.sl[s].onceki_aktif) {
					up_evs[0].value = s;
					for (int j = 0; j < 3; j++)
						kk_uibc_ev_besle_bolge(&st->uibc, &up_evs[j], st->yatay, ox, oy, ow, oh,
								       sx0, sy0, scw, sch, vw, vh, uibc_tx_gonder, st);
				}
			}
		}
		printf("UIBC_TX down=%lu move=%lu up=%lu key=%lu kenar=%lu panel=%lu hata=%lu\n",
		       st->uibc.tx_down, st->uibc.tx_move, st->uibc.tx_up, st->uibc.tx_key,
		       st->uibc.kenar_red, st->yp_panel_tik, st->uibc.tx_hata);
		olcum_ve_uibc_kaydet(st, 0);
		fflush(stdout);
		break;
	}
}

/* --- RTSP M1-M7 / M13 / M16 / M8 (Wi-Fi Display v1.1 + MS-WFDPE + MS-WDHCE) --- */
static void boru_temizle(struct e3_durum *st, int flush_dec)
{
	if (st->boru_acik) {
		pthread_mutex_lock(&st->rtp_mtx);
		st->rtp_bas = 0;
		st->rtp_say = 0;
		st->idr_istek_bayrak = 0;
		pthread_mutex_unlock(&st->rtp_mtx);
		pthread_mutex_lock(&st->coz_mtx);
	}
	if (flush_dec) {
		kk_ts_bitir(&st->ts);
		kk_h264_coz(&st->dec, NULL, 0, kare_yakala, st);
	}
	kk_ts_baslat(&st->ts, au_geldi, st);
	kk_h264_sifirla(&st->dec);
	st->dilim_bakildi = 0;
	if (st->boru_acik)
		pthread_mutex_unlock(&st->coz_mtx);
}

static void rtsp_kapat(struct e3_durum *st)
{
	int aktifti = (st->rtsp_fd >= 0 || st->ts.pes_au > 0);
	/* G162-A3: uibc-ozet yapi sifirlanmadan ONCE yazilir */
	if (st->ekran_alinmis) {
		olcum_ve_uibc_kaydet(st, 1);
		st->ozet_yazildi = 1;
	}
	uibc_kapat(st);
	if (st->rtsp_fd >= 0) {
		close(st->rtsp_fd);
		st->rtsp_fd = -1;
	}
	st->rtsp_baglaniyor = 0;
	st->rtsp_rx_n = 0;
	st->rtsp_akis = 0;
	st->rtsp_bekleyen = 0;
	st->rtsp_m2_gonderildi = 0;
	st->idr_bekleyen_cseq = 0;
	st->rtsp_url[0] = '\0';
	st->rtsp_sess[0] = '\0';
	st->anlik_fps_coz = 0;
	st->anlik_fps_ciz = 0;
	if (st->imlec.etkin) {
		kk_imlec_sifirla(&st->imlec);
		if (st->sunum_acik) {
			pthread_mutex_lock(&st->sunum_mtx);
			st->imlec_kopya = st->imlec.gor;
			st->imlec_kirli = 0;
			pthread_mutex_unlock(&st->sunum_mtx);
		}
	}
	boru_temizle(st, aktifti);
	__atomic_store_n(&st->son_rtp_ms, 0LL, __ATOMIC_RELAXED);
	st->son_w = 0;
	st->son_h = 0;
	st->arkaplan = 0;
	st->yp.kart_tip = KK_YP_KART_YOK;
	st->yp.sarj_onay_kip = -1;
	st->yp_gecici_son_ms = 0;
	st->yp_kart_son_ms = 0;
	st->yp_sarj_onay_son_ms = 0;
	unlink(arkaplan_dosya_yol());
	unlink(komut_dosya_yol());
	unlink(uibc_tus_dosya_yol());
	ekran_birak(st);
	durum_dosya_yaz(st, "bekliyor");
}

static int rtsp_baslat(struct e3_durum *st)
{
	struct sockaddr_in sa;
	int fd;

	rtsp_kapat(st);
	boru_temizle(st, 0);
	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) return -1;
	nb_yap(fd);
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr = st->peer_ip;
	sa.sin_port = htons((uint16_t)st->peer_rtsp_port);
	int r = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
	if (r < 0 && errno != EINPROGRESS) {
		close(fd);
		return -1;
	}
	st->rtsp_fd = fd;
	st->rtsp_baglaniyor = (r < 0) ? 1 : 0;
	st->rtsp_cseq = 0;
	printf("RTSP_OLAY baglan port=%u bekleyen=%d\n", st->peer_rtsp_port, st->rtsp_baglaniyor);
	fflush(stdout);
	return 0;
}

static int baslik_bul(const char *hdr, const char *ad, char *out, size_t max_out)
{
	size_t alen = strlen(ad);
	const char *p = hdr;

	while (*p) {
		const char *nl = strstr(p, "\r\n");
		size_t llen = nl ? (size_t)(nl - p) : strlen(p);
		if (llen > alen && strncasecmp(p, ad, alen) == 0 && p[alen] == ':') {
			const char *v = p + alen + 1;
			while (*v == ' ' || *v == '\t') v++;
			size_t vl = nl ? (size_t)(nl - v) : strlen(v);
			while (vl > 0 && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) vl--;
			if (vl >= max_out) vl = max_out - 1;
			memcpy(out, v, vl);
			out[vl] = '\0';
			return 1;
		}
		if (!nl) break;
		p = nl + 2;
	}
	return 0;
}

static int rtsp_yanit_gonder(struct e3_durum *st, int kod, const char *durum,
			     int cseq, const char *ek_hdr, const char *govde)
{
	char buf[3072];
	size_t glen = govde ? strlen(govde) : 0;
	int n;

	if (glen > 0)
		n = snprintf(buf, sizeof(buf),
			     "RTSP/1.0 %d %s\r\nCSeq: %d\r\n%sContent-Type: text/parameters\r\nContent-Length: %zu\r\n\r\n%s",
			     kod, durum, cseq, ek_hdr ? ek_hdr : "", glen, govde);
	else
		n = snprintf(buf, sizeof(buf),
			     "RTSP/1.0 %d %s\r\nCSeq: %d\r\n%s\r\n",
			     kod, durum, cseq, ek_hdr ? ek_hdr : "");
	if (n <= 0 || (size_t)n >= sizeof(buf)) return -1;
	return tam_yaz(st->rtsp_fd, buf, (size_t)n);
}

static void rtsp_m2_gonder(struct e3_durum *st)
{
	char buf[256];
	int cseq = ++st->rtsp_cseq;
	int n = snprintf(buf, sizeof(buf),
			 "OPTIONS * RTSP/1.0\r\nCSeq: %d\r\nRequire: org.wfa.wfd1.0\r\n\r\n", cseq);
	if (n > 0 && tam_yaz(st->rtsp_fd, buf, (size_t)n) == 0) {
		st->rtsp_bekleyen = 2;
		st->rtsp_m2++;
		printf("RTSP_TX M2 OPTIONS cseq=%d\n", cseq);
		fflush(stdout);
	}
}

static void rtsp_m6_gonder(struct e3_durum *st)
{
	char buf[512];
	int cseq = ++st->rtsp_cseq;
	const char *url = st->rtsp_url[0] ? st->rtsp_url : "rtsp://localhost/wfd1.0/streamid=0";
	int n = snprintf(buf, sizeof(buf),
			 "SETUP %s RTSP/1.0\r\nCSeq: %d\r\nTransport: RTP/AVP/UDP;unicast;client_port=%u\r\n\r\n",
			 url, cseq, st->rtp_port);
	if (n > 0 && tam_yaz(st->rtsp_fd, buf, (size_t)n) == 0) {
		st->rtsp_bekleyen = 6;
		st->rtsp_m6++;
		printf("RTSP_TX M6 SETUP cseq=%d rtp_port=%u\n", cseq, st->rtp_port);
		fflush(stdout);
	}
}

static void rtsp_m7_gonder(struct e3_durum *st)
{
	char buf[512];
	int cseq = ++st->rtsp_cseq;
	const char *url = st->rtsp_url[0] ? st->rtsp_url : "rtsp://localhost/wfd1.0/streamid=0";
	int n = snprintf(buf, sizeof(buf),
			 "PLAY %s RTSP/1.0\r\nCSeq: %d\r\nSession: %s\r\n\r\n",
			 url, cseq, st->rtsp_sess);
	if (n > 0 && tam_yaz(st->rtsp_fd, buf, (size_t)n) == 0) {
		st->rtsp_bekleyen = 7;
		st->rtsp_m7++;
		printf("RTSP_TX M7 PLAY cseq=%d\n", cseq);
		fflush(stdout);
	}
}

static void rtsp_pause_gonder(struct e3_durum *st)
{
	char buf[512];
	int cseq = ++st->rtsp_cseq;
	const char *url = st->rtsp_url[0] ? st->rtsp_url : "rtsp://localhost/wfd1.0/streamid=0";
	int n = snprintf(buf, sizeof(buf),
			 "PAUSE %s RTSP/1.0\r\nCSeq: %d\r\nSession: %s\r\n\r\n",
			 url, cseq, st->rtsp_sess);
	if (n > 0 && st->rtsp_fd >= 0 && tam_yaz(st->rtsp_fd, buf, (size_t)n) == 0) {
		printf("RTSP_TX PAUSE cseq=%d\n", cseq);
		fflush(stdout);
	}
}

/* G150 B4: M13 wfd_idr_request (en cok saniyede 1) */
static void rtsp_idr_iste(struct e3_durum *st, const char *neden)
{
	static const char govde[] = "wfd_idr_request\r\n";
	char buf[512];
	long long now;
	int cseq, n;

	if (!st->idr_acik || !st->rtsp_akis || st->rtsp_fd < 0)
		return;
	now = now_ms();
	if (st->son_idr_ms > 0 && now - st->son_idr_ms < 1000)
		return;
	cseq = ++st->rtsp_cseq;
	const char *url = st->rtsp_url[0] ? st->rtsp_url : "rtsp://localhost/wfd1.0";
	if (st->rtsp_sess[0])
		n = snprintf(buf, sizeof(buf),
			     "SET_PARAMETER %s RTSP/1.0\r\nCSeq: %d\r\nSession: %s\r\nContent-Type: text/parameters\r\nContent-Length: %zu\r\n\r\n%s",
			     url, cseq, st->rtsp_sess, sizeof(govde) - 1u, govde);
	else
		n = snprintf(buf, sizeof(buf),
			     "SET_PARAMETER %s RTSP/1.0\r\nCSeq: %d\r\nContent-Type: text/parameters\r\nContent-Length: %zu\r\n\r\n%s",
			     url, cseq, sizeof(govde) - 1u, govde);
	if (n > 0 && (size_t)n < sizeof(buf) && tam_yaz(st->rtsp_fd, buf, (size_t)n) == 0) {
		st->son_idr_ms = now;
		st->idr_bekleyen_cseq = cseq;
		st->idr_istek++;
		printf("RTSP_TX M13 IDR_ISTEK cseq=%d neden=%s top=%lu\n", cseq, neden ? neden : "-", st->idr_istek);
		fflush(stdout);
	}
}

static void rtsp_teardown_gonder(struct e3_durum *st)
{
	char buf[512];
	int cseq = ++st->rtsp_cseq;
	const char *url = st->rtsp_url[0] ? st->rtsp_url : "rtsp://localhost/wfd1.0/streamid=0";
	int n = snprintf(buf, sizeof(buf),
			 "TEARDOWN %s RTSP/1.0\r\nCSeq: %d\r\nSession: %s\r\n\r\n",
			 url, cseq, st->rtsp_sess);
	if (n > 0 && st->rtsp_fd >= 0) {
		tam_yaz(st->rtsp_fd, buf, (size_t)n);
		st->rtsp_teardown++;
		printf("RTSP_TX M8 TEARDOWN cseq=%d\n", cseq);
		fflush(stdout);
	}
	rtsp_kapat(st);
}

/* G150 B1: video_fmt icindeki 2. alan (pref) ve son iki alan (max-hres max-vres) --pref-mod ile uyarlanir */
static void m3_video_fmt_hazirla(const struct e3_durum *st, char *out, size_t max_out)
{
	if (!st->pref_mod) {
		snprintf(out, max_out, "%s", st->video_fmt);
		return;
	}
	/* 13 alan: nat pref prof lvl cea vesa hh lat min_s max_s s_enc max_h max_v */
	char tok[13][16];
	int nt = 0;
	const char *p = st->video_fmt;

	while (*p && nt < 13) {
		while (*p == ' ' || *p == '\t') p++;
		if (!*p) break;
		size_t l = 0;
		while (p[l] && p[l] != ' ' && p[l] != '\t' && l + 1 < sizeof(tok[0])) l++;
		memcpy(tok[nt], p, l);
		tok[nt][l] = '\0';
		nt++;
		p += l;
		while (*p && *p != ' ' && *p != '\t') p++;
	}
	if (nt < 13) {
		snprintf(out, max_out, "%s", st->video_fmt);
		return;
	}
	const char *mh = "0908"; /* 2312 */
	const char *mv = "0438"; /* 1080 */
	if (st->edid_profil == KK_EDID_AKICI) {
		mh = "0780"; /* 1920 (>= 1536, 1080p yedeklerini kesmez) */
		mv = "0438"; /* 1080 */
	} else if (st->edid_profil == KK_EDID_KESKIN) {
		mh = "0900"; /* 2304 */
		mv = "0438"; /* 1080 */
	}
	snprintf(out, max_out, "%s 01 %s %s %s %s %s %s %s %s %s %s %s",
		 tok[0], tok[2], tok[3], tok[4], tok[5], tok[6],
		 tok[7], tok[8], tok[9], tok[10], mh, mv);
}

static void rtsp_mesaj_isle(struct e3_durum *st, const char *hdr, const char *body)
{
	char cseq_s[32] = { 0 };
	int cseq = 0;

	if (baslik_bul(hdr, "CSeq", cseq_s, sizeof(cseq_s)))
		cseq = (int)parse_u32(cseq_s);

	if (strncmp(hdr, "RTSP/1.0 ", 9) == 0) {
		int kod = (int)parse_u32(hdr + 9);
		if (st->idr_bekleyen_cseq > 0 && cseq == st->idr_bekleyen_cseq) {
			st->idr_bekleyen_cseq = 0;
			if (kod == 200)
				st->idr_yanit_ok++;
			printf("RTSP_RX M13_YANIT kod=%d cseq=%d\n", kod, cseq);
			fflush(stdout);
			return;
		}
		if (st->rtsp_bekleyen == 2) {
			printf("RTSP_RX M2_YANIT kod=%d cseq=%d\n", kod, cseq);
			fflush(stdout);
			st->rtsp_bekleyen = 0;
		} else if (st->rtsp_bekleyen == 6) {
			char sess[128] = { 0 }, *sc;
			if (baslik_bul(hdr, "Session", sess, sizeof(sess))) {
				sc = strchr(sess, ';');
				if (sc) *sc = '\0';
				snprintf(st->rtsp_sess, sizeof(st->rtsp_sess), "%s", sess);
			}
			printf("RTSP_RX M6_YANIT kod=%d cseq=%d sess_len=%zu\n", kod, cseq, strlen(st->rtsp_sess));
			fflush(stdout);
			st->rtsp_bekleyen = 0;
			if (kod == 200)
				rtsp_m7_gonder(st);
		} else if (st->rtsp_bekleyen == 7) {
			printf("RTSP_RX M7_YANIT kod=%d cseq=%d\n", kod, cseq);
			fflush(stdout);
			st->rtsp_bekleyen = 0;
			if (kod == 200) {
				st->rtsp_akis = 1;
				__atomic_store_n(&st->son_rtp_ms, now_ms(), __ATOMIC_RELAXED);
				durum_dosya_yaz(st, "akis");
				if (st->fb_acik)
					ekran_al(st);
				printf("RTSP_DURUM=AKIS rtp_port=%u\n", st->rtp_port);
				fflush(stdout);
			}
		}
		return;
	}

	if (strncmp(hdr, "OPTIONS ", 8) == 0) {
		st->rtsp_m1++;
		printf("RTSP_RX M1 OPTIONS cseq=%d\n", cseq);
		fflush(stdout);
		rtsp_yanit_gonder(st, 200, "OK", cseq,
				  "Public: org.wfa.wfd1.0, SETUP, TEARDOWN, PLAY, PAUSE, GET_PARAMETER, SET_PARAMETER\r\n",
				  NULL);
		if (!st->rtsp_m2_gonderildi) {
			st->rtsp_m2_gonderildi = 1;
			rtsp_m2_gonder(st);
		}
		return;
	}

	if (strncmp(hdr, "PAUSE ", 6) == 0) {
		printf("RTSP_RX PAUSE cseq=%d\n", cseq);
		fflush(stdout);
		rtsp_yanit_gonder(st, 200, "OK", cseq, NULL, NULL);
		return;
	}

	if (strncmp(hdr, "GET_PARAMETER ", 14) == 0) {
		if (!body || body[0] == '\0') {
			st->rtsp_m16++;
			printf("RTSP_RX M16 KEEPALIVE cseq=%d\n", cseq);
			fflush(stdout);
			rtsp_yanit_gonder(st, 200, "OK", cseq, NULL, NULL);
			return;
		}
		char resp[2560];
		char keys_log[512];
		size_t ro = 0, ko = 0;
		const char *p = body;
		keys_log[0] = '\0';
		while (*p) {
			const char *nl = strpbrk(p, "\r\n");
			size_t ll = nl ? (size_t)(nl - p) : strlen(p);
			char key[96];
			if (ll > 0 && ll < sizeof(key)) {
				memcpy(key, p, ll);
				key[ll] = '\0';
				int guvenli = 1;
				for (size_t ki = 0; ki < ll; ki++) {
					char ch = key[ki];
					if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
					      (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) {
						guvenli = 0;
						break;
					}
				}
				if (guvenli && ko + ll + 2 < sizeof(keys_log))
					ko += (size_t)snprintf(keys_log + ko, sizeof(keys_log) - ko, "%s%s", ko ? "," : "", key);
				if (!strcmp(key, "wfd_video_formats")) {
					char vfmt[512];
					m3_video_fmt_hazirla(st, vfmt, sizeof(vfmt));
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
						"wfd_video_formats: %s\r\n", vfmt);
				} else if (!strcmp(key, "wfd_audio_codecs"))
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro, "wfd_audio_codecs: none\r\n");
				else if (!strcmp(key, "wfd_client_rtp_ports"))
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
						"wfd_client_rtp_ports: RTP/AVP/UDP;unicast %u 0 mode=play\r\n", st->rtp_port);
				else if (!strcmp(key, "wfd_content_protection"))
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro, "wfd_content_protection: none\r\n");
				else if (!strcmp(key, "wfd_uibc_capability"))
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro, "%s",
						kk_uibc_m3_satir(st->uibc.istendi));
				else if (!strcmp(key, "wfd_coupled_sink"))
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro, "wfd_coupled_sink: none\r\n");
				else if (!strcmp(key, "wfd_display_edid")) {
					if (st->edid_profil != KK_EDID_YOK) {
						uint8_t edid[128];
						char ehex[257];
						struct kk_edid_bilgi eb;
						kk_edid_uret(edid, st->edid_profil, st->edid_ppi, &eb);
						kk_edid_hex_yaz(edid, ehex);
						ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
							"wfd_display_edid: 0001 %s\r\n", ehex);
						printf("RTSP_TX M3_EDID profil=%s mod=%ux%u@%u mm=%ux%u cm=%ux%u ppi=%u\n",
						       edid_profil_ad(st->edid_profil), eb.w, eb.h, eb.hz,
						       eb.hmm, eb.vmm, eb.hcm, eb.vcm, eb.ppi);
						fflush(stdout);
					} else {
						ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
							"wfd_display_edid: none\r\n");
					}
				} else if (!strcmp(key, "wfd_idr_request_capability")) {
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
						"wfd_idr_request_capability: %d\r\n", st->idr_acik ? 1 : 0);
				} else if (!strcmp(key, "microsoft_format_change_capability")) {
					if (st->bicim_degis)
						ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
							"microsoft_format_change_capability: supported\r\n");
					else
						ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
							"microsoft_format_change_capability: none\r\n");
				} else if (!strcmp(key, "microsoft_cursor")) {
					if (st->imlec.etkin && st->imlec.fd >= 0)
						ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
							"microsoft_cursor: none 0080 0080 %04x\r\n", st->imlec.port & 0xffffu);
					else
						ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
							"microsoft_cursor: none\r\n");
				} else if (!strcmp(key, "microsoft_latency_management_capability")) {
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
						"microsoft_latency_management_capability: %s\r\n",
						st->lat_mgmt_istendi ? "supported" : "none");
				} else if (!strcmp(key, "microsoft_latency_management_version")) {
					if (st->lat_mgmt_istendi)
						ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
							"microsoft_latency_management_version: 1.0\r\n");
				} else if (!strcmp(key, "microsoft_max_buffering_delay")) {
					if (st->lat_mgmt_istendi)
						ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro,
							"microsoft_max_buffering_delay: %d\r\n",
							st->akicilik ? 50 : 0);
				} else if (!strcmp(key, "wfd_standby_resume_capability"))
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro, "wfd_standby_resume_capability: none\r\n");
				else if (!strcmp(key, "wfd_3d_video_formats"))
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro, "wfd_3d_video_formats: none\r\n");
				else if (!strcmp(key, "wfd_I2C"))
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro, "wfd_I2C: none\r\n");
				else if (!strcmp(key, "wfd_connector_type"))
					ro += (size_t)snprintf(resp + ro, sizeof(resp) - ro, "wfd_connector_type: 05\r\n");
			}
			if (!nl) break;
			p = nl;
			while (*p == '\r' || *p == '\n') p++;
		}
		st->rtsp_m3++;
		printf("RTSP_RX M3 GET_PARAMETER cseq=%d yanit_boy=%zu keys=%s\n", cseq, ro, keys_log[0] ? keys_log : "-");
		fflush(stdout);
		rtsp_yanit_gonder(st, 200, "OK", cseq, NULL, resp);
		return;
	}

	if (strncmp(hdr, "SET_PARAMETER ", 14) == 0) {
		int trig_setup = 0, trig_td = 0, trig_pause = 0, trig_play = 0;
		int video_degisti = 0;
		const char *p = body ? body : "";
		while (*p) {
			const char *nl = strpbrk(p, "\r\n");
			size_t ll = nl ? (size_t)(nl - p) : strlen(p);
			if (ll > 21 && strncmp(p, "wfd_presentation_URL:", 21) == 0) {
				const char *v = p + 21;
				while (*v == ' ' || *v == '\t') v++;
				size_t ul = 0;
				while (v[ul] && v[ul] != ' ' && v[ul] != '\r' && v[ul] != '\n' && ul + 1 < sizeof(st->rtsp_url))
					ul++;
				if (ul > 7 && strncmp(v, "rtsp://", 7) == 0) {
					memcpy(st->rtsp_url, v, ul);
					st->rtsp_url[ul] = '\0';
				}
			} else if (ll > 18 && strncmp(p, "wfd_video_formats:", 18) == 0) {
				char vbuf[256];
				const char *v = p + 18;
				while (*v == ' ' || *v == '\t') v++;
				size_t vl = (size_t)((p + ll) - v);
				if (vl >= sizeof(vbuf)) vl = sizeof(vbuf) - 1;
				memcpy(vbuf, v, vl);
				vbuf[vl] = '\0';
				int mh = 0;
				int mfps = m4_video_logla(vbuf, &mh);
				if (mfps > 0)
					st->m4_fps = mfps;
				if (mh > 0)
					st->m4_sec_h = mh;
				video_degisti = 1;
			} else if (ll > 27 && strncmp(p, "wfd_preferred_display_mode:", 27) == 0) {
				char vbuf[256];
				const char *v = p + 27;
				while (*v == ' ' || *v == '\t') v++;
				size_t vl = (size_t)((p + ll) - v);
				if (vl >= sizeof(vbuf)) vl = sizeof(vbuf) - 1;
				memcpy(vbuf, v, vl);
				vbuf[vl] = '\0';
				st->pref_mod_rx_say++;
				m4_pref_mod_logla(vbuf);
				video_degisti = 1;
			} else if ((ll > 19 && strncmp(p, "wfd2_video_formats:", 19) == 0) ||
				   (ll > 24 && strncmp(p, "microsoft_video_formats:", 24) == 0) ||
				   (ll > 17 && strncmp(p, "microsoft_cursor:", 17) == 0) ||
				   (ll > 28 && strncmp(p, "microsoft_latency_management", 28) == 0)) {
				char lbuf[160];
				size_t sl = ll < sizeof(lbuf) - 1 ? ll : sizeof(lbuf) - 1;
				for (size_t k = 0; k < sl; k++) {
					char ch = p[k];
					lbuf[k] = ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') ||
						   (ch >= 'A' && ch <= 'Z') || ch == '_' || ch == ':' || ch == ' ') ? ch : '_';
				}
				lbuf[sl] = '\0';
				if (strncmp(p, "microsoft_latency_management", 28) == 0)
					st->lat_mgmt_aktif = 1;
				printf("RTSP_RX M4_EK %s\n", lbuf);
				fflush(stdout);
			} else if (ll > 20 && strncmp(p, "wfd_uibc_capability:", 20) == 0) {
				char ubuf[256];
				const char *v = p + 20;
				while (*v == ' ' || *v == '\t') v++;
				size_t vl = (size_t)((p + ll) - v);
				if (vl >= sizeof(ubuf)) vl = sizeof(ubuf) - 1;
				memcpy(ubuf, v, vl);
				ubuf[vl] = '\0';
				kk_uibc_cap_coz(&st->uibc, ubuf);
				printf("RTSP_RX M4_UIBC port=%u mt=%d hidc=%d fare=%d kbd=%d ham=\"%s\"\n",
				       st->uibc.port, st->uibc.multitouch, st->uibc.hidc,
				       st->uibc.hidc_fare, st->uibc.hidc_kbd, st->uibc.m4_ham);
				olcum_ve_uibc_kaydet(st, 0);
				fflush(stdout);
			} else if (ll > 17 && strncmp(p, "wfd_uibc_setting:", 17) == 0) {
				const char *v = p + 17;
				while (*v == ' ' || *v == '\t') v++;
				if (strncmp(v, "enable", 6) == 0) {
					snprintf(st->uibc.m14_durum, sizeof(st->uibc.m14_durum), "enable");
					printf("RTSP_RX UIBC_SET enable port=%u hidc=%d mt=%d fare=%d kbd=%d\n",
					       st->uibc.port, st->uibc.hidc, st->uibc.multitouch,
					       st->uibc.hidc_fare, st->uibc.hidc_kbd);
					fflush(stdout);
					st->uibc.etkin = 1;
					uibc_baslat(st);
				} else if (strncmp(v, "disable", 7) == 0) {
					snprintf(st->uibc.m14_durum, sizeof(st->uibc.m14_durum), "disable");
					printf("RTSP_RX UIBC_SET disable\n");
					fflush(stdout);
					uibc_baglanti_kapat(st);
					olcum_ve_uibc_kaydet(st, 0);
				}
			} else if (ll > 19 && strncmp(p, "wfd_trigger_method:", 19) == 0) {
				const char *v = p + 19;
				while (*v == ' ' || *v == '\t') v++;
				if (strncmp(v, "SETUP", 5) == 0) trig_setup = 1;
				else if (strncmp(v, "TEARDOWN", 8) == 0) trig_td = 1;
				else if (strncmp(v, "PAUSE", 5) == 0) trig_pause = 1;
				else if (strncmp(v, "PLAY", 4) == 0) trig_play = 1;
			}
			if (!nl) break;
			p = nl;
			while (*p == '\r' || *p == '\n') p++;
		}
		rtsp_yanit_gonder(st, 200, "OK", cseq, NULL, NULL);
		if (trig_setup) {
			st->rtsp_m5++;
			printf("RTSP_RX M5 TRIGGER_SETUP cseq=%d\n", cseq);
			fflush(stdout);
			rtsp_m6_gonder(st);
		} else if (trig_td) {
			printf("RTSP_RX M5 TRIGGER_TEARDOWN cseq=%d\n", cseq);
			fflush(stdout);
			rtsp_teardown_gonder(st);
		} else if (trig_pause) {
			printf("RTSP_RX M5 TRIGGER_PAUSE cseq=%d\n", cseq);
			fflush(stdout);
			rtsp_pause_gonder(st);
		} else if (trig_play) {
			printf("RTSP_RX M5 TRIGGER_PLAY cseq=%d\n", cseq);
			fflush(stdout);
			rtsp_m7_gonder(st);
		} else {
			st->rtsp_m4++;
			printf("RTSP_RX M4 SET_PARAMETER cseq=%d url_var=%d akis=%d\n",
			       cseq, st->rtsp_url[0] != 0, st->rtsp_akis);
			fflush(stdout);
			/* G150 B2: Oturum ici M4 yeniden pazarlik -> baglantiyi koparmadan cozucuyu tazele */
			if (st->bicim_degis && st->rtsp_akis && video_degisti) {
				if (st->boru_acik) {
					pthread_mutex_lock(&st->rtp_mtx);
					st->rtp_bas = 0;
					st->rtp_say = 0;
					pthread_mutex_unlock(&st->rtp_mtx);
					pthread_mutex_lock(&st->coz_mtx);
				}
				sunum_bosa_bekle(st);
				kk_ts_yeniden_kur(&st->ts);
				int rc_dec = kk_h264_yeniden_kur(&st->dec);
				st->dilim_bakildi = 0;
				if (st->boru_acik)
					pthread_mutex_unlock(&st->coz_mtx);
				st->bicim_degis_say++;
				printf("RTSP_OLAY bicim_degis=#%lu dec_rc=%d\n", st->bicim_degis_say, rc_dec);
				fflush(stdout);
			}
		}
	}
}

static void rtsp_oku(struct e3_durum *st)
{
	if (st->rtsp_rx_n + 1 >= sizeof(st->rtsp_rx)) {
		rtsp_kapat(st);
		return;
	}
	ssize_t r = recv(st->rtsp_fd, st->rtsp_rx + st->rtsp_rx_n, sizeof(st->rtsp_rx) - 1 - st->rtsp_rx_n, 0);
	if (r <= 0) {
		if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
			return;
		printf("RTSP_OLAY baglanti_kapandi\n");
		fflush(stdout);
		rtsp_kapat(st);
		return;
	}
	st->rtsp_rx_n += (size_t)r;
	st->rtsp_rx[st->rtsp_rx_n] = '\0';

	while (st->rtsp_fd >= 0) {
		char *sep = strstr(st->rtsp_rx, "\r\n\r\n");
		char cl_s[32] = { 0 };
		size_t hlen, clen = 0, tot;
		char hdr[4096], body[4096];

		if (!sep) break;
		hlen = (size_t)(sep - st->rtsp_rx) + 4u;
		if (hlen >= sizeof(hdr)) { rtsp_kapat(st); break; }
		memcpy(hdr, st->rtsp_rx, hlen);
		hdr[hlen] = '\0';
		if (baslik_bul(hdr, "Content-Length", cl_s, sizeof(cl_s)))
			clen = parse_u32(cl_s);
		if (clen >= sizeof(body)) { rtsp_kapat(st); break; }
		tot = hlen + clen;
		if (st->rtsp_rx_n < tot) break;
		memcpy(body, st->rtsp_rx + hlen, clen);
		body[clen] = '\0';
		memmove(st->rtsp_rx, st->rtsp_rx + tot, st->rtsp_rx_n - tot);
		st->rtsp_rx_n -= tot;
		st->rtsp_rx[st->rtsp_rx_n] = '\0';
		if (st->ekran_alinmis)
			st->son_rtp_ms = now_ms();
		rtsp_mesaj_isle(st, hdr, body);
	}
}

/* --- MS-MICE TCP 7250 --- */
static void mice_istemci_kapat(struct e3_durum *st)
{
	int vardi = (st->mice_fd >= 0);
	if (st->mice_fd >= 0) {
		close(st->mice_fd);
		st->mice_fd = -1;
	}
	st->mice_rx_n = 0;
	st->kaynak_ad[0] = '\0';
	if (vardi && (st->rtsp_fd >= 0 || st->ekran_alinmis))
		rtsp_kapat(st);
	else
		durum_dosya_yaz(st, "bekliyor");
}

static void mice_mesaj_isle(struct e3_durum *st, const unsigned char *m, unsigned sz)
{
	unsigned ver = m[2], cmd = m[3], pos = 4u;
	unsigned rtsp_port = 7236u;
	int fn_len = -1, sid_len = -1, rport_var = 0;

	if (ver != 0x01u) {
		st->mice_err++;
		printf("MICE_HATA surum=0x%02x\n", ver);
		fflush(stdout);
		mice_istemci_kapat(st);
		return;
	}
	while (pos < sz) {
		unsigned t, tl;
		if (pos + 3u > sz) { st->mice_err++; mice_istemci_kapat(st); return; }
		t = m[pos];
		tl = kk_mdns_be16(m + pos + 1u);
		pos += 3u;
		if (tl == 0 || pos + tl > sz) { st->mice_err++; mice_istemci_kapat(st); return; }
		if (t == 0x00u) {
			if (tl > 520u || (tl & 1u)) { st->mice_err++; mice_istemci_kapat(st); return; }
			fn_len = (int)tl;
			utf16le_kaynak_coz(m + pos, tl, st->kaynak_ad, sizeof(st->kaynak_ad));
		} else if (t == 0x02u) {
			if (tl != 2u) { st->mice_err++; mice_istemci_kapat(st); return; }
			rtsp_port = kk_mdns_be16(m + pos);
			if (rtsp_port == 0) { st->mice_err++; mice_istemci_kapat(st); return; }
			rport_var = 1;
		} else if (t == 0x03u) {
			if (tl != 16u) { st->mice_err++; mice_istemci_kapat(st); return; }
			sid_len = (int)tl;
		}
		pos += tl;
	}

	if (cmd == 0x01u) {
		st->mice_src_ready++;
		st->peer_rtsp_port = rtsp_port;
		printf("MICE_OLAY cmd=SOURCE_READY boy=%u rtsp_port=%u port_tlv=%d fn_boy=%d sid_boy=%d\n",
		       sz, rtsp_port, rport_var, fn_len, sid_len);
		fflush(stdout);
		durum_dosya_yaz(st, "baglandi");
		if (st->peer_ip_var)
			rtsp_baslat(st);
	} else if (cmd == 0x02u) {
		st->mice_stop++;
		printf("MICE_OLAY cmd=STOP_PROJECTION boy=%u\n", sz);
		fflush(stdout);
		if (st->rtsp_fd >= 0 && st->rtsp_akis)
			rtsp_teardown_gonder(st);
		else
			rtsp_kapat(st);
		mice_istemci_kapat(st);
	} else if (cmd == 0x03u || cmd == 0x04u) {
		st->mice_sec_red++;
		printf("MICE_OLAY cmd=0x%02x boy=%u sonuc=sifresiz_e3_red\n", cmd, sz);
		fflush(stdout);
		mice_istemci_kapat(st);
	} else {
		st->mice_err++;
		printf("MICE_HATA bilinmeyen_cmd=0x%02x boy=%u\n", cmd, sz);
		fflush(stdout);
		mice_istemci_kapat(st);
	}
}

static void mice_oku(struct e3_durum *st)
{
	if (st->mice_rx_n >= sizeof(st->mice_rx)) { st->mice_err++; mice_istemci_kapat(st); return; }
	ssize_t r = recv(st->mice_fd, st->mice_rx + st->mice_rx_n, sizeof(st->mice_rx) - st->mice_rx_n, 0);
	if (r <= 0) {
		if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
			return;
		mice_istemci_kapat(st);
		return;
	}
	st->mice_rx_n += (size_t)r;
	while (st->mice_fd >= 0 && st->mice_rx_n >= 2u) {
		unsigned sz = kk_mdns_be16(st->mice_rx);
		if (sz < 4u || sz > 1024u) { st->mice_err++; mice_istemci_kapat(st); return; }
		if (st->mice_rx_n < sz) break;
		unsigned char msg[1024];
		memcpy(msg, st->mice_rx, sz);
		memmove(st->mice_rx, st->mice_rx + sz, st->mice_rx_n - sz);
		st->mice_rx_n -= sz;
		mice_mesaj_isle(st, msg, sz);
	}
}

static int tcp_dinle_ac(unsigned port, int loopback_yalniz)
{
	struct sockaddr_in sa;
	int fd = socket(AF_INET, SOCK_STREAM, 0), bir = 1;
	if (fd < 0) return -1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &bir, sizeof(bir));
	nb_yap(fd);
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = loopback_yalniz ? htonl(INADDR_LOOPBACK) : htonl(INADDR_ANY);
	sa.sin_port = htons((uint16_t)port);
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(fd, 4) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static int udp_dinle_ac(unsigned port, int loopback_yalniz, int rcvbuf)
{
	struct sockaddr_in sa;
	int fd = socket(AF_INET, SOCK_DGRAM, 0), bir = 1;
	if (fd < 0) return -1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &bir, sizeof(bir));
	if (rcvbuf > 0)
		setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
	nb_yap(fd);
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = loopback_yalniz ? htonl(INADDR_LOOPBACK) : htonl(INADDR_ANY);
	sa.sin_port = htons((uint16_t)port);
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

/* G162-A2: Ayri UDP alim is parcacigi (yalniz poll+recv -> halka tampon) ve ayri cozme is parcacigi */
static void *rtp_rx_dongu(void *arg)
{
	struct e3_durum *st = (struct e3_durum *)arg;
	unsigned char rbuf[2048];

	while (!__atomic_load_n(&st->boru_dur, __ATOMIC_RELAXED)) {
		struct pollfd pfd;
		pfd.fd = st->rtp_fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		int pr = poll(&pfd, 1, 50);
		if (pr <= 0 || !(pfd.revents & POLLIN))
			continue;
		int eklenen = 0;
		while (!__atomic_load_n(&st->boru_dur, __ATOMIC_RELAXED)) {
			ssize_t r = recv(st->rtp_fd, rbuf, sizeof(rbuf), 0);
			if (r <= 0)
				break;
			long long ru = mono_us();
			__atomic_store_n(&st->son_rtp_ms, ru / 1000LL, __ATOMIC_RELAXED);
			pthread_mutex_lock(&st->rtp_mtx);
			if (st->rtp_say >= KK_RTP_HALKA_N) {
				st->rtp_bas = (st->rtp_bas + 1) % KK_RTP_HALKA_N;
				st->rtp_say--;
				st->rtp_halka_tasma++;
			}
			int idx = (st->rtp_bas + st->rtp_say) % KK_RTP_HALKA_N;
			st->rtp_halka[idx].rx_us = ru;
			st->rtp_halka[idx].len = (uint16_t)r;
			memcpy(st->rtp_halka[idx].veri, rbuf, (size_t)r);
			st->rtp_say++;
			pthread_mutex_unlock(&st->rtp_mtx);
			eklenen++;
			int uyandir = __atomic_load_n(&st->akicilik, __ATOMIC_RELAXED) ? 64 : 4;
			if (eklenen >= uyandir) {
				pthread_cond_signal(&st->rtp_cv);
				eklenen = 0;
			}
		}
		if (eklenen > 0)
			pthread_cond_signal(&st->rtp_cv);
	}
	return NULL;
}

static void *coz_dongu(void *arg)
{
	struct e3_durum *st = (struct e3_durum *)arg;
	struct kk_rtp_pkt pkt;

	for (;;) {
		pthread_mutex_lock(&st->rtp_mtx);
		while (st->rtp_say == 0 && !__atomic_load_n(&st->boru_dur, __ATOMIC_RELAXED))
			pthread_cond_wait(&st->rtp_cv, &st->rtp_mtx);
		if (st->rtp_say == 0 && __atomic_load_n(&st->boru_dur, __ATOMIC_RELAXED)) {
			pthread_mutex_unlock(&st->rtp_mtx);
			break;
		}
		pkt = st->rtp_halka[st->rtp_bas];
		st->rtp_bas = (st->rtp_bas + 1) % KK_RTP_HALKA_N;
		st->rtp_say--;
		pthread_mutex_unlock(&st->rtp_mtx);

		pthread_mutex_lock(&st->coz_mtx);
		unsigned long eski_kayip = st->ts.rtp_kayip;
		unsigned long eski_tsh = st->ts.ts_hata;
		if (st->sunum_acik) pthread_mutex_lock(&st->sunum_mtx);
		kk_olcum_rtp_ekle(&st->olcum, pkt.rx_us);
		if (st->sunum_acik) pthread_mutex_unlock(&st->sunum_mtx);
		if (st->au_rtp_us == 0)
			st->au_rtp_us = pkt.rx_us;
		kk_ts_rtp_besle(&st->ts, pkt.veri, (size_t)pkt.len);
		int k_art = (st->ts.rtp_kayip > eski_kayip);
		int t_art = (st->ts.ts_hata > eski_tsh);
		pthread_mutex_unlock(&st->coz_mtx);

		if (k_art)
			idr_talep_isaretle(st, "rtp_kayip");
		else if (t_art)
			idr_talep_isaretle(st, "ts_hata");
	}
	return NULL;
}

static int boru_baslat(struct e3_durum *st)
{
	st->rtp_halka = (struct kk_rtp_pkt *)calloc(KK_RTP_HALKA_N, sizeof(*st->rtp_halka));
	if (!st->rtp_halka)
		return -1;
	st->rtp_bas = 0;
	st->rtp_say = 0;
	st->boru_dur = 0;
	pthread_mutex_init(&st->rtp_mtx, NULL);
	pthread_cond_init(&st->rtp_cv, NULL);
	pthread_mutex_init(&st->coz_mtx, NULL);
	st->boru_acik = 1;
	if (pthread_create(&st->coz_th, NULL, coz_dongu, st) != 0) {
		st->boru_acik = 0;
		free(st->rtp_halka);
		st->rtp_halka = NULL;
		return -1;
	}
	if (pthread_create(&st->rtp_th, NULL, rtp_rx_dongu, st) != 0) {
		__atomic_store_n(&st->boru_dur, 1, __ATOMIC_RELAXED);
		pthread_cond_signal(&st->rtp_cv);
		pthread_join(st->coz_th, NULL);
		st->boru_acik = 0;
		free(st->rtp_halka);
		st->rtp_halka = NULL;
		return -1;
	}
	return 0;
}

static void boru_durdur(struct e3_durum *st)
{
	if (!st->boru_acik)
		return;
	__atomic_store_n(&st->boru_dur, 1, __ATOMIC_RELAXED);
	pthread_mutex_lock(&st->rtp_mtx);
	pthread_cond_broadcast(&st->rtp_cv);
	pthread_mutex_unlock(&st->rtp_mtx);
	pthread_join(st->rtp_th, NULL);
	pthread_join(st->coz_th, NULL);
	pthread_cond_destroy(&st->rtp_cv);
	pthread_mutex_destroy(&st->rtp_mtx);
	pthread_mutex_destroy(&st->coz_mtx);
	free(st->rtp_halka);
	st->rtp_halka = NULL;
	st->boru_acik = 0;
}

/* G150 B3: UDP imlec soketini bosalt, degisim varsa 60 Hz sunum parcacigini uyandir */
static void imlec_bosalt(struct e3_durum *st)
{
	unsigned char ibuf[4096];
	int tur = 0, degisti = 0;
	long long t_rx = 0;

	if (st->imlec.fd < 0)
		return;
	while (tur < 64) {
		ssize_t r = recv(st->imlec.fd, ibuf, sizeof(ibuf), 0);
		if (r <= 0)
			break;
		t_rx = mono_us();
		st->son_rtp_ms = t_rx / 1000LL;
		if (kk_imlec_udp_isle(&st->imlec, ibuf, (size_t)r, t_rx))
			degisti = 1;
		tur++;
	}
	if (degisti && st->fb_acik && st->sunum_acik) {
		pthread_mutex_lock(&st->sunum_mtx);
		st->imlec_kopya = st->imlec.gor;
		st->imlec_kirli = 1;
		st->imlec_istek_us = t_rx;
		pthread_cond_signal(&st->sunum_cv_hazir);
		pthread_mutex_unlock(&st->sunum_mtx);
	}
}

static int ts_dosya_kos(struct e3_durum *st, const char *yol)
{
	uint8_t buf[188 * 32];
	FILE *f = fopen(yol, "rb");
	size_t n;

	if (!f) {
		perror("ts-girdi");
		return 1;
	}
	st->dosya_mod = 1;
	if (st->fb_acik) {
		ekran_al(st);
		yp_tazele(st, 1);
	}
	kk_ts_baslat(&st->ts, au_geldi, st);
	while (!dur_istek && (n = fread(buf, 1, sizeof(buf), f)) > 0) {
		kk_ts_ham_besle(&st->ts, buf, n);
	}
	fclose(f);
	kk_ts_bitir(&st->ts);
	kk_h264_coz(&st->dec, NULL, 0, kare_yakala, st);
	sunum_bosa_bekle(st);
	st->akis_son_ms = now_ms();
	const char *tut = getenv("KK_TS_TUT_SN");
	if (tut && parse_u32(tut) > 0u) {
		unsigned sn = parse_u32(tut);
		if (sn > 15u) sn = 15u;
		for (unsigned s = 0; s < sn && !dur_istek; s++) {
			yp_tazele(st, 1);
			sleep(1);
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	struct e3_durum st;
	const char *ts_girdi = NULL;
	long long bas_ms, son_duyuru_ms = 0;
	int duyuru_say = 0, rc = 0;

	memset(&st, 0, sizeof(st));
	/* G162-C: Sistem saati UTC kalir, yalniz bu surecte yerel Turkiye saati */
	if (access("/usr/share/zoneinfo/Europe/Istanbul", R_OK) == 0)
		setenv("TZ", "Europe/Istanbul", 1);
	else
		setenv("TZ", "<+03>-3", 1);
	tzset();
	{
		const char *tt = getenv("KK_MICE_THREAD_TIP");
		if (tt && !strcmp(tt, "slice")) st.thread_tip_tercih = 1;
		else if (tt && !strcmp(tt, "frame")) st.thread_tip_tercih = 2;
	}
	st.iface = "wlan0";
	st.mice_port = KK_MICE_TCP_PORT;
	st.wfd_rtsp_port = 0u;
	st.rtp_port = 19000u;
	st.imlec.port = 19002u;
	st.imlec.fd = -1;
	st.uibc.tcp_fd = -1;
	st.uibc.ev_fd = -1;
	for (int i = 0; i < 4; i++)
		st.uibc_evs[i] = -1;
	st.dokun_dev = getenv("KK_UIBC_DEV");
	st.sure_sn = 600u;
	st.rtp_timeout_ms = 1800u;
	st.yatay = 1;
	snprintf(st.yon_ad, sizeof(st.yon_ad), "yatay_sag");
	st.yon_dosya = getenv("KK_MICE_YON_DOSYA");
	st.threads = 4;
	st.drm_iste = 1;
	st.gpu_iste = 1;
	st.vsync_iste = 1;
	st.edid_profil = KK_EDID_YOK;
	st.edid_ppi = 0u;
	st.olcek = KK_OLCEK_SIGDIR;
	st.olcek_dosya = getenv("KK_MICE_OLCEK_DOSYA");
	st.akicilik = 0;
	st.lat_mgmt_istendi = 1;
	st.akicilik_dosya = getenv("KK_MICE_AKICILIK_DOSYA");
	st.yanpanel_acik = 1;
	st.yanpanel_dosya = getenv("KK_MICE_YANPANEL_DOSYA");
	st.yp.basili_dugme = -1;
	st.yp.sarj_onay_kip = -1;
	st.yp_slot_dugme = -1;
	st.yp_slot_sol_kutu = -1;
	kk_perf_baslat_yap(&st.perf);
	st.olcum_run_yol = getenv("KK_MICE_OLCUM_DOSYA");
	if (!st.olcum_run_yol || !st.olcum_run_yol[0]) st.olcum_run_yol = "/run/kk-mice/olcum-son.txt";
	st.olcum_kal_yol = "/var/lib/kk-kok/son-olcum.txt";
	st.uibc_run_yol = getenv("KK_MICE_UIBC_OZET_DOSYA");
	if (!st.uibc_run_yol || !st.uibc_run_yol[0]) st.uibc_run_yol = "/run/kk-mice/uibc-ozet.txt";
	st.uibc_kal_yol = "/var/lib/kk-kok/son-uibc-ozet.txt";
	pthread_mutex_init(&st.yp_mtx, NULL);
	st.yp_mtx_var = 1;
	st.video_fmt = "28 00 01 02 00000020 00000000 00000000 00 0000 0000 00 none none";
	st.durum_dosya = getenv("KK_MICE_DURUM_DOSYA");
	st.mdns_fd = st.unicast_fd = st.listen_fd = st.wfd_listen_fd = st.mice_fd = st.rtsp_fd = st.rtp_fd = -1;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--iface") && i + 1 < argc) st.iface = argv[++i];
		else if (!strcmp(argv[i], "--mice-port") && i + 1 < argc) st.mice_port = parse_u32(argv[++i]);
		else if (!strcmp(argv[i], "--rtp-port") && i + 1 < argc) st.rtp_port = parse_u32(argv[++i]);
		else if (!strcmp(argv[i], "--sure") && i + 1 < argc) st.sure_sn = parse_u32(argv[++i]);
		else if (!strcmp(argv[i], "--video-fmt") && i + 1 < argc) st.video_fmt = argv[++i];
		else if (!strcmp(argv[i], "--mod") && i + 1 < argc) {
			const char *m = argv[++i];
			if (!strcmp(m, "720p60"))
				st.video_fmt = "30 00 01 04 00000040 00000000 00000000 00 0000 0000 00 none none";
			else if (!strcmp(m, "1080p30"))
				st.video_fmt = "38 00 01 08 00000080 00000000 00000000 00 0000 0000 00 none none";
			else if (!strcmp(m, "1080p60"))
				st.video_fmt = "40 00 01 10 00000100 00000000 00000000 00 0000 0000 00 none none";
			else if (!strcmp(m, "hepsi"))
				st.video_fmt = "30 00 01 10 000001e0 00000000 00000000 00 0000 0000 00 none none";
			else
				st.video_fmt = "28 00 01 02 00000020 00000000 00000000 00 0000 0000 00 none none";
		} else if (!strcmp(argv[i], "--edid-tam")) {
			st.edid_profil = KK_EDID_PANEL;
		} else if (!strcmp(argv[i], "--edid-oran") && i + 1 < argc) {
			st.edid_profil = edid_profil_coz(argv[++i]);
		} else if (!strcmp(argv[i], "--pref-mod")) {
			st.pref_mod = 1;
		} else if (!strcmp(argv[i], "--edid-olcek")) {
			if (st.edid_ppi == 0u) st.edid_ppi = 190u;
			if (st.edid_profil == KK_EDID_YOK) st.edid_profil = KK_EDID_16X9;
		} else if (!strcmp(argv[i], "--edid-olcek-ppi") && i + 1 < argc) {
			st.edid_ppi = parse_u32(argv[++i]);
			if (st.edid_profil == KK_EDID_YOK) st.edid_profil = KK_EDID_16X9;
		} else if (!strcmp(argv[i], "--bicim-degis")) {
			st.bicim_degis = 1;
		} else if (!strcmp(argv[i], "--imlec")) {
			st.imlec.etkin = 1;
		} else if (!strcmp(argv[i], "--imlec-port") && i + 1 < argc) {
			st.imlec.etkin = 1;
			st.imlec.port = parse_u32(argv[++i]);
		} else if (!strcmp(argv[i], "--idr")) {
			st.idr_acik = 1;
		} else if (!strcmp(argv[i], "--uibc")) {
			st.uibc.istendi = 1;
		} else if (!strcmp(argv[i], "--uibc-tam")) {
			st.uibc.istendi = 2;
		} else if (!strcmp(argv[i], "--uibc-fare")) {
			st.uibc.istendi = 3;
		} else if (!strcmp(argv[i], "--thread-tip") && i + 1 < argc) {
			const char *tv = argv[++i];
			if (!strcmp(tv, "slice")) st.thread_tip_tercih = 1;
			else if (!strcmp(tv, "frame")) st.thread_tip_tercih = 2;
			else st.thread_tip_tercih = 0;
		} else if (!strcmp(argv[i], "--akicilik") && i + 1 < argc) {
			const char *av = argv[++i];
			st.akicilik = (!strcmp(av, "akici") || !strcmp(av, "1")) ? 1 : 0;
		} else if (!strcmp(argv[i], "--akicilik-dosya") && i + 1 < argc) {
			st.akicilik_dosya = argv[++i];
		} else if (!strcmp(argv[i], "--yanpanel") && i + 1 < argc) {
			const char *yv = argv[++i];
			st.yanpanel_acik = (!strcmp(yv, "kapali") || !strcmp(yv, "0")) ? 0 : 1;
		} else if (!strcmp(argv[i], "--yanpanel-dosya") && i + 1 < argc) {
			st.yanpanel_dosya = argv[++i];
		} else if (!strcmp(argv[i], "--perf-yok")) {
			st.perf.devre_disi = 1;
		} else if (!strcmp(argv[i], "--olcum-dosya") && i + 1 < argc) {
			st.olcum_run_yol = argv[++i];
			st.olcum_kal_yol = NULL;
		} else if (!strcmp(argv[i], "--uibc-ozet-dosya") && i + 1 < argc) {
			st.uibc_run_yol = argv[++i];
			st.uibc_kal_yol = NULL;
		} else if (!strcmp(argv[i], "--dokun-dev") && i + 1 < argc) {
			st.dokun_dev = argv[++i];
		} else if (!strcmp(argv[i], "--olcek") && i + 1 < argc) st.olcek = olcek_coz(argv[++i]);
		else if (!strcmp(argv[i], "--olcek-dosya") && i + 1 < argc) st.olcek_dosya = argv[++i];
		else if (!strcmp(argv[i], "--yon-dosya") && i + 1 < argc) st.yon_dosya = argv[++i];
		else if (!strcmp(argv[i], "--rtp-zaman-asimi") && i + 1 < argc) st.rtp_timeout_ms = parse_u32(argv[++i]);
		else if (!strcmp(argv[i], "--fb-yalniz")) { st.drm_iste = 0; st.gpu_iste = 0; }
		else if (!strcmp(argv[i], "--no-gpu") || !strcmp(argv[i], "--cpu-ciz")) st.gpu_iste = 0;
		else if (!strcmp(argv[i], "--wfd-p2p")) st.wfd_rtsp_port = 7236u;
		else if (!strcmp(argv[i], "--wfd-rtsp-port") && i + 1 < argc) st.wfd_rtsp_port = parse_u32(argv[++i]);
		else if (!strcmp(argv[i], "--vsync-yok")) st.vsync_iste = 0;
		else if (!strcmp(argv[i], "--durum-dosya") && i + 1 < argc) st.durum_dosya = argv[++i];
		else if (!strcmp(argv[i], "--yon") && i + 1 < argc) {
			st.yatay = yon_coz(argv[++i], st.yon_ad, sizeof(st.yon_ad));
		} else if (!strcmp(argv[i], "--threads") && i + 1 < argc) st.threads = (int)parse_u32(argv[++i]);
		else if (!strcmp(argv[i], "--fb-yok")) st.fb_yok = 1;
		else if (!strcmp(argv[i], "--ts-girdi") && i + 1 < argc) ts_girdi = argv[++i];
		else if (!strcmp(argv[i], "--sim-mdns") && i + 1 < argc) { st.sim_mod = 1; st.sim_mdns_port = parse_u32(argv[++i]); }
		else if (!strcmp(argv[i], "--sim-ip") && i + 1 < argc) {
			if (parse_ipv4(argv[++i], st.wlan_ip) < 0) { printf("HATA: --sim-ip\n"); return 64; }
		} else {
			printf("kullanim: %s [--iface wlan0] [--mod 720p30|720p60|1080p30|1080p60|hepsi] "
			       "[--pref-mod] [--edid-oran akici|keskin|panel|16x9] [--edid-olcek] [--edid-olcek-ppi 190] "
			       "[--bicim-degis] [--imlec] [--imlec-port 19002] [--idr] [--uibc] [--dokun-dev yol] "
			       "[--olcek sigdir|doldur|uzat|panel] [--fb-yalniz] [--vsync-yok] [--sure 600] "
			       "[--yon yatay|dikey] [--threads 4] [--ts-girdi dosya.ts]\n", argv[0]);
			return 64;
		}
	}

	signal(SIGTERM, sig_yakala);
	signal(SIGINT, sig_yakala);
	signal(SIGPIPE, SIG_IGN);

	if (st.imlec.etkin) {
		if (kk_imlec_ac(&st.imlec) < 0) {
			printf("UYARI: libz yuklenemedi, donanim imleci kapatildi\n");
			fflush(stdout);
			st.imlec.etkin = 0;
		}
	}

	yon_dosya_denetle(&st);
	olcek_dosya_denetle(&st);
	akicilik_dosya_denetle(&st);
	yanpanel_dosya_denetle(&st);
	if (st.sim_mod && !getenv("KK_PERF_ZORLA")) {
		st.olcum_kal_yol = NULL;
		st.uibc_kal_yol = NULL;
	}
	if (kk_h264_ac(&st.dec, st.threads) < 0) {
		printf("HATA: H.264 cozucu yuklenemedi (libavcodec/openh264)\n");
		kk_imlec_kapat(&st.imlec);
		return 2;
	}
	if (!st.fb_yok) {
		if (st.gpu_iste && st.drm_iste && kk_gpu_ac(&st.gpu, st.yatay, st.olcek) == 0) {
			st.gpu_aktif = 1;
			st.fb_acik = 1;
			sunum_baslat(&st);
		} else if (kk_fb_ac(&st.fb, st.yatay, st.drm_iste, st.vsync_iste, st.olcek, st.imlec.etkin) == 0) {
			st.fb_acik = 1;
			sunum_baslat(&st);
		} else {
			printf("UYARI: fb acilamadi, yalniz cozme kipi\n");
			fflush(stdout);
		}
	}

	if (ts_girdi) {
		printf("E3_HAZIR kip=dosya cozucu=%s fb=%d gpu=%d(%s) drm=%d vsync=%d olcek=%s yon=%s threads=%d\n",
		       st.dec.ad, st.fb_acik, st.gpu_aktif, st.gpu_aktif ? st.gpu.renderer : "cpu",
		       st.gpu_aktif ? 1 : st.fb.drm_aktif, st.fb.vsync_etkin, olcek_ad(st.olcek),
		       st.yatay ? "yatay" : "dikey", st.threads);
		fflush(stdout);
		rc = ts_dosya_kos(&st, ts_girdi);
		goto bitir;
	}

	if (st.sim_mod) {
		if (!st.wlan_ip[0]) { st.wlan_ip[0] = 127; st.wlan_ip[3] = 1; }
		st.mdns_fd = udp_dinle_ac(st.sim_mdns_port, 1, 0);
		if (st.mdns_fd < 0) { perror("sim-mdns"); rc = 1; goto bitir; }
	} else {
		struct sockaddr_ll sll;
		struct ifreq ifr;

		st.ifidx = (int)if_nametoindex(st.iface);
		if (!st.ifidx) { printf("HATA: arayuz yok\n"); rc = 1; goto bitir; }
		st.mdns_fd = socket(AF_PACKET, SOCK_DGRAM, htons(ETH_P_IP));
		if (st.mdns_fd < 0) { perror("af_packet"); rc = 1; goto bitir; }
		memset(&ifr, 0, sizeof(ifr));
		strncpy(ifr.ifr_name, st.iface, IFNAMSIZ - 1);
		if (ioctl(st.mdns_fd, SIOCGIFADDR, &ifr) < 0) { perror("SIOCGIFADDR"); rc = 1; goto bitir; }
		memcpy(st.wlan_ip, &((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr, 4);
		memset(&sll, 0, sizeof(sll));
		sll.sll_family = AF_PACKET;
		sll.sll_protocol = htons(ETH_P_IP);
		sll.sll_ifindex = st.ifidx;
		if (bind(st.mdns_fd, (struct sockaddr *)&sll, sizeof(sll)) < 0) { perror("bind af_packet"); rc = 1; goto bitir; }
		nb_yap(st.mdns_fd);
		st.unicast_fd = udp_dinle_ac(0, 0, 0);
	}

	st.listen_fd = tcp_dinle_ac(st.mice_port, st.sim_mod);
	if (st.listen_fd < 0) { perror("listen 7250"); rc = 1; goto bitir; }
	if (st.wfd_rtsp_port > 0u) {
		st.wfd_listen_fd = tcp_dinle_ac(st.wfd_rtsp_port, st.sim_mod);
		if (st.wfd_listen_fd < 0) { perror("listen wfd-rtsp"); rc = 1; goto bitir; }
	}
	st.rtp_fd = udp_dinle_ac(st.rtp_port, st.sim_mod, 8 * 1024 * 1024);
	if (st.rtp_fd < 0) { perror("rtp udp"); rc = 1; goto bitir; }
	if (st.imlec.etkin) {
		st.imlec.fd = udp_dinle_ac(st.imlec.port, st.sim_mod, 256 * 1024);
		if (st.imlec.fd < 0) {
			perror("imlec udp");
			st.imlec.etkin = 0;
		}
	}
	kk_ts_baslat(&st.ts, au_geldi, &st);
	if (boru_baslat(&st) < 0) {
		perror("boru_baslat");
		rc = 1;
		goto bitir;
	}

	printf("E3_HAZIR kip=%s cozucu=%s fb=%d gpu=%d(%s) drm=%d vsync=%d pref=%d edid=%s ppi=%u bicim=%d imlec=%d:%u idr=%d uibc=%s olcek=%s akicilik=%s yanpanel=%d perf=%d yon=%s(%d) threads=%d mice_port=%u rtp_port=%u rtp_to=%u sure=%u\n",
	       st.sim_mod ? "sim" : "cihaz", st.dec.ad, st.fb_acik, st.gpu_aktif,
	       st.gpu_aktif ? st.gpu.renderer : "cpu",
	       st.gpu_aktif ? 1 : st.fb.drm_aktif, st.fb.vsync_etkin,
	       st.pref_mod, edid_profil_ad(st.edid_profil), st.edid_ppi, st.bicim_degis,
	       st.imlec.etkin, st.imlec.etkin ? st.imlec.port : 0u, st.idr_acik,
	       kk_uibc_kip_ad(st.uibc.istendi), olcek_ad(st.olcek),
	       st.akicilik ? "akici" : "hizli", st.yanpanel_acik, st.perf.devre_disi ? 0 : 1,
	       st.yon_ad, st.yatay, st.threads,
	       st.mice_port, st.rtp_port, st.rtp_timeout_ms, st.sure_sn);
	fflush(stdout);
	durum_dosya_yaz(&st, "bekliyor");

	bas_ms = now_ms();
	st.son_isi_ms = bas_ms;
	while (!dur_istek) {
		long long now = now_ms();
		if (st.sure_sn && (now - bas_ms) >= (long long)st.sure_sn * 1000LL)
			break;

		if ((!st.sim_mod || getenv("KK_PERF_ZORLA")) && now - st.son_isi_ms >= 2000) {
			int tmc = soc_sicaklik_mc();
			st.son_isi_ms = now;
			if (st.perf.acik && tmc >= 60000)
				kk_perf_sicak_denetle(&st.perf, tmc);
			if (tmc >= 65000) {
				printf("E3_SICAKLIK dur soc_mc=%d\n", tmc);
				fflush(stdout);
				break;
			}
		}

		if (st.rtsp_akis && st.kare_coz > 0 && now - st.son_rapor_ms >= 1000) {
			long long dt_ms = st.son_rapor_ms ? (now - st.son_rapor_ms) : 1000LL;
			unsigned long dc = st.kare_coz - st.son_rapor_coz;
			unsigned long dz = st.kare_ciz - st.son_rapor_ciz;
			unsigned long db = st.ts.rtp_bayt - st.son_rapor_bayt;
			unsigned long kbps = dt_ms > 0 ? (unsigned long)((unsigned long long)db * 8ULL / (unsigned long long)dt_ms) : 0;
			double cm = st.kare_coz ? ((double)st.coz_top_us / 1000.0 / (double)st.kare_coz) : 0.0;
			double zm = st.kare_ciz ? ((double)st.ciz_top_us / 1000.0 / (double)st.kare_ciz) : 0.0;
			double vm = st.kare_ciz ? ((double)st.vbl_top_us / 1000.0 / (double)st.kare_ciz) : 0.0;
			double igm = st.imlec_ciz_say ? ((double)st.imlec_gec_top_us / 1000.0 / (double)st.imlec_ciz_say) : 0.0;
			int tmc = st.sim_mod ? -1 : soc_sicaklik_mc();
			olcek_dosya_denetle(&st);
			printf("E3_AKIS t=%lld fps_coz=%lu fps_ciz=%lu kare_coz=%lu kare_ciz=%lu dusen=%lu coz_hata=%lu rtp=%lu kayip=%lu idr=%lu imlec_ciz=%lu imlec_ms=%.2f kbps=%lu w=%d h=%d coz_ms=%.2f ciz_ms=%.2f vbl_ms=%.2f flips=%llu soc_mc=%d\n",
			       (now - bas_ms) / 1000LL, dc, dz, st.kare_coz, st.kare_ciz, st.kare_dusen,
			       st.dec.coz_hata, st.ts.rtp_pkt, st.ts.rtp_kayip, st.idr_istek,
			       st.imlec_ciz_say, igm, kbps, st.son_w, st.son_h, cm, zm, vm,
			       st.gpu_aktif ? st.gpu.flip_say : st.fb.flip_say, tmc);
			fflush(stdout);
			st.anlik_fps_coz = dc;
			st.anlik_fps_ciz = dz;
			durum_dosya_yaz(&st, st.arkaplan ? "arkaplan" : "akis");
			st.son_rapor_ms = now;
			st.son_rapor_coz = st.kare_coz;
			st.son_rapor_ciz = st.kare_ciz;
			st.son_rapor_bayt = st.ts.rtp_bayt;
		}

		if (now - st.komut_son_ms >= 50) {
			komut_dosya_denetle(&st);
			st.komut_son_ms = now;
		}
		if (now - st.son_ayar_ms >= 500) {
			olcek_dosya_denetle(&st);
			yon_dosya_denetle(&st);
			akicilik_dosya_denetle(&st);
			yanpanel_dosya_denetle(&st);
			st.son_ayar_ms = now;
		}
		if (st.ekran_alinmis) {
			yp_tazele(&st, 0);
			if (now - st.son_olcum_yaz_ms >= 5000) {
				olcum_ve_uibc_kaydet(&st, 0);
				st.son_olcum_yaz_ms = now;
			}
		}

		if (st.boru_acik) {
			char ineden[32] = {0};
			int ivar = 0;
			pthread_mutex_lock(&st.rtp_mtx);
			if (st.idr_istek_bayrak) {
				ivar = 1;
				snprintf(ineden, sizeof(ineden), "%s", st.idr_istek_neden);
				st.idr_istek_bayrak = 0;
			}
			pthread_mutex_unlock(&st.rtp_mtx);
			if (ivar)
				rtsp_idr_iste(&st, ineden);
		}

		long long son_r = __atomic_load_n(&st.son_rtp_ms, __ATOMIC_RELAXED);
		if (st.ekran_alinmis && st.rtp_timeout_ms > 0 && son_r > 0 &&
		    now - son_r >= (long long)st.rtp_timeout_ms) {
			printf("E3_ZAMAN_ASIMI sessiz_ms=%lld\n", now - son_r);
			fflush(stdout);
			rtsp_kapat(&st);
			mice_istemci_kapat(&st);
		}

		if (!st.sim_mod && duyuru_say < 2 && (duyuru_say == 0 || now - son_duyuru_ms >= 1000)) {
			if (mdns_gonder_mcast(&st, 120u, 1, NULL) == 0) {
				st.mdns_tx_duyuru++;
				printf("MDNS_OLAY duyuru=#%d\n", duyuru_say + 1);
				fflush(stdout);
			}
			duyuru_say++;
			son_duyuru_ms = now;
		}

		struct pollfd pf[14];
		int nf = 0, i_mdns = -1, i_lst = -1, i_wfd = -1, i_mice = -1, i_rtsp = -1, i_im = -1, i_uibc = -1;
		int i_evs[4] = { -1, -1, -1, -1 };

		if (!st.arkaplan && (st.ekran_alinmis || (st.uibc.tcp_fd >= 0 && !st.uibc.baglaniyor)) &&
		    !st.sim_mod && (now - st.uibc_son_tara_ms) >= 500) {
			uibc_ev_tara(&st);
			st.uibc_son_tara_ms = now;
		}

		i_mdns = nf; pf[nf].fd = st.mdns_fd; pf[nf].events = POLLIN; pf[nf++].revents = 0;
		i_lst = nf; pf[nf].fd = st.listen_fd; pf[nf].events = POLLIN; pf[nf++].revents = 0;
		if (st.wfd_listen_fd >= 0) {
			i_wfd = nf; pf[nf].fd = st.wfd_listen_fd; pf[nf].events = POLLIN; pf[nf++].revents = 0;
		}
		if (st.imlec.fd >= 0) {
			i_im = nf; pf[nf].fd = st.imlec.fd; pf[nf].events = POLLIN; pf[nf++].revents = 0;
		}
		if (st.mice_fd >= 0) {
			i_mice = nf; pf[nf].fd = st.mice_fd; pf[nf].events = POLLIN; pf[nf++].revents = 0;
		}
		if (st.rtsp_fd >= 0) {
			i_rtsp = nf; pf[nf].fd = st.rtsp_fd;
			pf[nf].events = st.rtsp_baglaniyor ? POLLOUT : POLLIN;
			pf[nf++].revents = 0;
		}
		if (st.uibc.tcp_fd >= 0) {
			i_uibc = nf; pf[nf].fd = st.uibc.tcp_fd;
			pf[nf].events = st.uibc.baglaniyor ? POLLOUT : POLLIN;
			pf[nf++].revents = 0;
		}
		if (!st.arkaplan && (st.ekran_alinmis || (st.uibc.tcp_fd >= 0 && !st.uibc.baglaniyor))) {
			for (int k = 0; k < 4; k++) {
				if (st.uibc_evs[k] >= 0) {
					i_evs[k] = nf;
					pf[nf].fd = st.uibc_evs[k];
					pf[nf].events = POLLIN;
					pf[nf++].revents = 0;
				}
			}
		}

		int pr = poll(pf, (nfds_t)nf, 25);
		if (pr <= 0)
			continue;

		if (i_im >= 0 && (pf[i_im].revents & POLLIN))
			imlec_bosalt(&st);
		if (pf[i_mdns].revents & POLLIN)
			mdns_oku(&st);

		if (pf[i_lst].revents & POLLIN) {
			struct sockaddr_in cli;
			socklen_t cl = sizeof(cli);
			int cfd = accept(st.listen_fd, (struct sockaddr *)&cli, &cl);
			if (cfd >= 0) {
				nb_yap(cfd);
				if (st.mice_fd >= 0) {
					close(cfd);
				} else {
					st.mice_fd = cfd;
					st.mice_rx_n = 0;
					st.peer_ip = cli.sin_addr;
					st.peer_ip_var = 1;
					st.mice_kabul++;
					printf("MICE_OLAY kabul=#%lu\n", st.mice_kabul);
					fflush(stdout);
				}
			}
		}

		if (i_wfd >= 0 && (pf[i_wfd].revents & POLLIN)) {
			struct sockaddr_in cli;
			socklen_t cl = sizeof(cli);
			int cfd = accept(st.wfd_listen_fd, (struct sockaddr *)&cli, &cl);
			if (cfd >= 0) {
				nb_yap(cfd);
				if (st.rtsp_fd >= 0) {
					close(cfd);
				} else {
					rtsp_kapat(&st);
					kk_ts_baslat(&st.ts, au_geldi, &st);
					kk_h264_sifirla(&st.dec);
					st.peer_ip = cli.sin_addr;
					st.peer_ip_var = 1;
					st.rtsp_fd = cfd;
					st.rtsp_baglaniyor = 0;
					st.rtsp_cseq = 0;
					printf("WFD_RTSP_OLAY kabul port=%u\n", st.wfd_rtsp_port);
					fflush(stdout);
				}
			}
		}

		if (i_mice >= 0 && (pf[i_mice].revents & (POLLIN | POLLHUP | POLLERR)))
			mice_oku(&st);

		if (i_rtsp >= 0) {
			if (st.rtsp_baglaniyor && (pf[i_rtsp].revents & (POLLOUT | POLLERR | POLLHUP))) {
				int err = 0;
				socklen_t el = sizeof(err);
				getsockopt(st.rtsp_fd, SOL_SOCKET, SO_ERROR, &err, &el);
				if (err == 0) {
					st.rtsp_baglaniyor = 0;
					printf("RTSP_OLAY baglandi\n");
					fflush(stdout);
				} else {
					printf("RTSP_HATA baglanti_err=%d\n", err);
					fflush(stdout);
					rtsp_kapat(&st);
				}
			} else if (!st.rtsp_baglaniyor && (pf[i_rtsp].revents & (POLLIN | POLLHUP | POLLERR))) {
				rtsp_oku(&st);
			}
		}

		if (i_uibc >= 0) {
			if (st.uibc.baglaniyor && (pf[i_uibc].revents & (POLLOUT | POLLERR | POLLHUP))) {
				int err = 0;
				socklen_t el = sizeof(err);
				getsockopt(st.uibc.tcp_fd, SOL_SOCKET, SO_ERROR, &err, &el);
				if (err == 0) {
					st.uibc.baglaniyor = 0;
					int dr = st.uibc.hidc ? kk_uibc_hidc_desc_gonder(&st.uibc, uibc_tx_gonder, &st) : 0;
					printf("UIBC_OLAY baglandi hidc_desc=%d kbd_desc=%d\n", dr, st.uibc.hidc_kbd_desc_gitti);
					yp_tazele(&st, 1);
					olcum_ve_uibc_kaydet(&st, 0);
					fflush(stdout);
				} else {
					printf("UIBC_HATA baglanti_err=%d\n", err);
					fflush(stdout);
					uibc_baglanti_kapat(&st);
				}
			} else if (!st.uibc.baglaniyor && (pf[i_uibc].revents & (POLLHUP | POLLERR))) {
				printf("UIBC_OLAY kapandi\n");
				fflush(stdout);
				uibc_baglanti_kapat(&st);
			}
		}
		for (int k = 0; k < 4; k++) {
			if (i_evs[k] >= 0 && (pf[i_evs[k]].revents & (POLLIN | POLLERR | POLLHUP)))
				uibc_ev_oku_idx(&st, k);
		}
	}

	if (!st.sim_mod && st.mdns_fd >= 0) {
		if (mdns_gonder_mcast(&st, 0u, 1, NULL) == 0)
			st.mdns_tx_veda++;
	}

bitir:
	if (st.rtsp_fd >= 0 && st.rtsp_akis)
		rtsp_teardown_gonder(&st);
	else
		rtsp_kapat(&st);
	boru_durdur(&st);
	sunum_durdur(&st);
	ekran_birak(&st);
	kk_perf_kapat(&st.perf);
	if (st.durum_dosya && st.durum_dosya[0])
		unlink(st.durum_dosya);
	mice_istemci_kapat(&st);
	if (st.rtp_fd >= 0) close(st.rtp_fd);
	if (st.wfd_listen_fd >= 0) close(st.wfd_listen_fd);
	if (st.listen_fd >= 0) close(st.listen_fd);
	if (st.unicast_fd >= 0) close(st.unicast_fd);
	if (st.mdns_fd >= 0) close(st.mdns_fd);
	kk_imlec_kapat(&st.imlec);
	int gpu_kullanildi = st.gpu_aktif;
	unsigned long long flips_top = st.gpu_aktif ? st.gpu.flip_say : st.fb.flip_say;
	int drm_kullanildi = st.gpu_aktif ? 1 : st.fb.drm_aktif;
	if (st.gpu_aktif) {
		kk_gpu_kapat(&st.gpu);
		st.gpu_aktif = 0;
	}
	kk_fb_kapat(&st.fb);
	kk_h264_kapat(&st.dec);
	for (int yi = 0; yi < KK_YUV_N; yi++) {
		free(st.yuva[yi].y);
		free(st.yuva[yi].u);
		free(st.yuva[yi].v);
	}
	if (st.yp_mtx_var) pthread_mutex_destroy(&st.yp_mtx);

	double coz_ms = st.kare_coz ? ((double)st.coz_top_us / 1000.0 / (double)st.kare_coz) : 0.0;
	double ciz_ms = st.kare_ciz ? ((double)st.ciz_top_us / 1000.0 / (double)st.kare_ciz) : 0.0;
	double vbl_ms = st.kare_ciz ? ((double)st.vbl_top_us / 1000.0 / (double)st.kare_ciz) : 0.0;
	double im_ms = st.imlec_ciz_say ? ((double)st.imlec_gec_top_us / 1000.0 / (double)st.imlec_ciz_say) : 0.0;
	long long akis_ms = (st.akis_bas_ms && st.akis_son_ms > st.akis_bas_ms) ? (st.akis_son_ms - st.akis_bas_ms) : 0;
	double fps_coz = akis_ms > 0 ? ((double)st.kare_coz * 1000.0 / (double)akis_ms) : 0.0;
	double fps_ciz = akis_ms > 0 ? ((double)st.kare_ciz * 1000.0 / (double)akis_ms) : 0.0;
	double kbps_ort = akis_ms > 0 ? ((double)st.ts.rtp_bayt * 8.0 / (double)akis_ms) : 0.0;

	printf("E3_OZET cozucu=%s gpu=%d drm=%d flips=%llu olcek=%s mdns_sorgu=%lu mdns_duyuru=%lu mdns_yanit=%lu mdns_veda=%lu mice_kabul=%lu src_ready=%lu stop=%lu sec_red=%lu mice_err=%lu rtsp_m1=%lu m2=%lu m3=%lu m4=%lu m5=%lu m6=%lu m7=%lu m16=%lu td=%lu bicim_degis=%lu pref_rx=%lu idr_istek=%lu idr_ok=%lu imlec_pkt=%lu imlec_konum=%lu imlec_sekil=%lu imlec_devam=%lu imlec_png_ok=%lu imlec_ciz=%lu imlec_ms=%.2f uibc_down=%lu uibc_move=%lu uibc_up=%lu uibc_kenar=%lu uibc_hata=%lu rtp_pkt=%lu rtp_bayt=%lu rtp_kayip=%lu kbps=%.0f ts_pkt=%lu pes_au=%lu kare_coz=%lu kare_ciz=%lu dusen=%lu coz_hata=%lu akis_ms=%lld fps_coz=%.2f fps_ciz=%.2f coz_ms=%.2f ciz_ms=%.2f vbl_ms=%.2f son_w=%d son_h=%d\n",
	       st.dec.ad[0] ? st.dec.ad : "yok", gpu_kullanildi, drm_kullanildi, flips_top, olcek_ad(st.olcek),
	       st.mdns_rx_sorgu, st.mdns_tx_duyuru, st.mdns_tx_yanit, st.mdns_tx_veda,
	       st.mice_kabul, st.mice_src_ready, st.mice_stop, st.mice_sec_red, st.mice_err,
	       st.rtsp_m1, st.rtsp_m2, st.rtsp_m3, st.rtsp_m4, st.rtsp_m5, st.rtsp_m6, st.rtsp_m7,
	       st.rtsp_m16, st.rtsp_teardown, st.bicim_degis_say, st.pref_mod_rx_say,
	       st.idr_istek, st.idr_yanit_ok,
	       st.imlec.rx_pkt, st.imlec.rx_konum, st.imlec.rx_sekil, st.imlec.rx_devam,
	       st.imlec.png_ok, st.imlec_ciz_say, im_ms,
	       st.uibc.tx_down, st.uibc.tx_move, st.uibc.tx_up, st.uibc.kenar_red, st.uibc.tx_hata,
	       st.ts.rtp_pkt, st.ts.rtp_bayt, st.ts.rtp_kayip, kbps_ort, st.ts.ts_pkt, st.ts.pes_au,
	       st.kare_coz, st.kare_ciz, st.kare_dusen, st.dec.coz_hata, akis_ms, fps_coz, fps_ciz,
	       coz_ms, ciz_ms, vbl_ms, st.son_w, st.son_h);
	fflush(stdout);
	return rc;
}
