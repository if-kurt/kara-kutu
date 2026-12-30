/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G159-B1/B2/A4: Win+K oturum olcumu, performans kipi ve UIBC ozet yazicisi.
 * - B1: Kare gosterim araligi (p50/p95/p99/max), RTP varis titremesi, cozme/cizim/vbl sureleri,
 *       CPU frekansi ve cpuidle uyku sureleri, Wi-Fi yoklama araligi + bant + sinyal.
 * - B2: Yalniz Win+K oturumu surerken PM QoS (/dev/cpu_dma_latency=0), cpufreq=performance
 *       ve hi1102 kk_m3b_kesme_yedek_ms=100 acar; oturum bitince onceki degerlere geri doner.
 * - Kural 22: SSID, BSSID, MAC, IP veya bilgisayar adi ASLA okunmaz / basilmaz.
 * - GLIBC <= 2.34 guvenli (strtol/strtoull kullanmaz).
 */
#ifndef KK_OLCUM_PERF_H
#define KK_OLCUM_PERF_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include "kk_uibc.h"

#define KK_OLC_DT_N	2048u
#define KK_OLC_SURE_N	1024u

struct kk_olcum {
	uint32_t dt_us[KK_OLC_DT_N];
	uint32_t dt_n, dt_i;
	long long son_ciz_us;
	unsigned long underrun_say;	/* G161-B4: Akici FIFO kuyruk bosalma sayaci */
	unsigned long lfw_atla_say;	/* G161-B4: Hizli kipinde vblank oncesi daha taze kareye atlama */

	uint32_t rtp_jit_us[KK_OLC_DT_N];
	uint32_t rtp_jit_n, rtp_jit_i;
	long long son_rtp_us;
	long long son_rtp_dt_us;

	uint32_t coz_us[KK_OLC_SURE_N];
	uint32_t coz_n, coz_i;
	uint32_t ciz_us[KK_OLC_SURE_N];
	uint32_t ciz_n, ciz_i;
	uint32_t vbl_us[KK_OLC_SURE_N];
	uint32_t vbl_n, vbl_i;
	uint32_t e2e_us[KK_OLC_SURE_N];	/* G163-D: RTP varisindan ekrana basisa boru hatti gecikmesi */
	uint32_t e2e_n, e2e_i;
	/* G186-E1/E2: Tampon derinligi + MS-WFDPE gecikme yonetimi + imlec ozeti */
	unsigned long long tampon_top;
	unsigned long tampon_n;
	uint32_t tampon_max;
	int lat_mgmt_destek;
	int lat_mgmt_aktif;
	int imlec_etkin;
	double imlec_ort_ms;

	unsigned long long bas_s0_us, bas_s1_us, bas_s2_us;
	int bas_alindi;
	int wifi_freq;
	int wifi_rssi;
};

struct kk_perf {
	int devre_disi;
	int acik;
	int sicak_dusuruldu;	/* G159 devam: SoC >= 60 °C -> performance yerine taban yukseltilmis schedutil */
	int dma_lat_fd;
	char eski_gov0[32];
	char eski_gov4[32];
	char eski_min0[32];
	char eski_min4[32];
	char eski_yoklama[32];
	int gov0_yazildi;
	int gov4_yazildi;
	int min0_yazildi;
	int min4_yazildi;
	int yoklama_yazildi;
};

static inline unsigned long long kk_parse_u64(const char *s)
{
	unsigned long long v = 0;
	if (!s) return 0;
	while (*s == ' ' || *s == '\t' || *s == '\n') s++;
	while (*s >= '0' && *s <= '9') {
		v = v * 10ULL + (unsigned long long)(*s - '0');
		s++;
	}
	return v;
}

static inline int kk_parse_s32(const char *s)
{
	int neg = 0, v = 0;
	if (!s) return 0;
	while (*s == ' ' || *s == '\t') s++;
	if (*s == '-') { neg = 1; s++; }
	while (*s >= '0' && *s <= '9') {
		v = v * 10 + (*s - '0');
		s++;
	}
	return neg ? -v : v;
}

static inline int kk_sys_oku(const char *yol, char *out, size_t max_out)
{
	int fd = open(yol, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		if (max_out) out[0] = '\0';
		return -1;
	}
	ssize_t n = read(fd, out, max_out - 1);
	close(fd);
	if (n < 0) {
		out[0] = '\0';
		return -1;
	}
	out[n] = '\0';
	while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' '))
		out[--n] = '\0';
	return 0;
}

static inline int kk_sys_yaz(const char *yol, const char *deger)
{
	int fd = open(yol, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	size_t l = strlen(deger);
	ssize_t w = write(fd, deger, l);
	close(fd);
	return (w == (ssize_t)l) ? 0 : -1;
}

static inline void kk_atomic_yaz(const char *yol, const char *veri)
{
	char tmp[320];
	const char *sl;
	int fd;
	size_t len;

	if (!yol || !yol[0] || !veri)
		return;
	sl = strrchr(yol, '/');
	if (sl && sl > yol) {
		char dir[300];
		size_t dl = (size_t)(sl - yol);
		if (dl < sizeof(dir)) {
			memcpy(dir, yol, dl);
			dir[dl] = '\0';
			mkdir(dir, 0755);
		}
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", yol);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return;
	len = strlen(veri);
	if (write(fd, veri, len) == (ssize_t)len) {
		close(fd);
		rename(tmp, yol);
	} else {
		close(fd);
		unlink(tmp);
	}
}

/* Wi-Fi yalniz freq (MHz) ve signal (dBm) oku; SSID/BSSID satirlari asla saklanmaz (Kural 22) */
static inline void kk_wifi_sinyal_oku(const char *iface, int *freq_out, int *rssi_out)
{
	char cmd[128], line[256];
	int freq = 0, rssi = 0;

	if (!iface || !iface[0]) iface = "wlan0";
	/* Yalniz harf/rakam arayuz adina izin ver */
	for (size_t i = 0; iface[i]; i++) {
		char c = iface[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
			return;
	}
	snprintf(cmd, sizeof(cmd), "iw dev %s link 2>/dev/null", iface);
	FILE *fp = popen(cmd, "r");
	if (fp) {
		while (fgets(line, sizeof(line), fp)) {
			const char *p = strstr(line, "freq:");
			if (p)
				freq = kk_parse_s32(p + 5);
			p = strstr(line, "signal:");
			if (p)
				rssi = kk_parse_s32(p + 7);
		}
		pclose(fp);
	}
	if (freq_out) *freq_out = freq;
	if (rssi_out) *rssi_out = rssi;
}

static inline void kk_cpuidle_oku(unsigned long long *s0, unsigned long long *s1, unsigned long long *s2)
{
	char b[64];
	*s0 = (kk_sys_oku("/sys/devices/system/cpu/cpu0/cpuidle/state0/time", b, sizeof(b)) == 0) ? kk_parse_u64(b) : 0ULL;
	*s1 = (kk_sys_oku("/sys/devices/system/cpu/cpu0/cpuidle/state1/time", b, sizeof(b)) == 0) ? kk_parse_u64(b) : 0ULL;
	*s2 = (kk_sys_oku("/sys/devices/system/cpu/cpu0/cpuidle/state2/time", b, sizeof(b)) == 0) ? kk_parse_u64(b) : 0ULL;
}

static inline void kk_olcum_sifirla(struct kk_olcum *o, int sim_mod, const char *iface)
{
	memset(o, 0, sizeof(*o));
	if (!sim_mod || getenv("KK_PERF_ZORLA")) {
		kk_cpuidle_oku(&o->bas_s0_us, &o->bas_s1_us, &o->bas_s2_us);
		o->bas_alindi = 1;
		kk_wifi_sinyal_oku(iface, &o->wifi_freq, &o->wifi_rssi);
	}
}

static inline void kk_olcum_ciz_ekle(struct kk_olcum *o, long long now_us, uint32_t ciz_u, uint32_t vbl_u)
{
	if (o->son_ciz_us > 0 && now_us > o->son_ciz_us) {
		long long dt = now_us - o->son_ciz_us;
		if (dt > 0 && dt < 2000000LL) {
			o->dt_us[o->dt_i] = (uint32_t)dt;
			o->dt_i = (o->dt_i + 1u) % KK_OLC_DT_N;
			if (o->dt_n < KK_OLC_DT_N) o->dt_n++;
		}
	}
	o->son_ciz_us = now_us;
	o->ciz_us[o->ciz_i] = ciz_u;
	o->ciz_i = (o->ciz_i + 1u) % KK_OLC_SURE_N;
	if (o->ciz_n < KK_OLC_SURE_N) o->ciz_n++;
	o->vbl_us[o->vbl_i] = vbl_u;
	o->vbl_i = (o->vbl_i + 1u) % KK_OLC_SURE_N;
	if (o->vbl_n < KK_OLC_SURE_N) o->vbl_n++;
}

static inline void kk_olcum_coz_ekle(struct kk_olcum *o, uint32_t coz_u)
{
	o->coz_us[o->coz_i] = coz_u;
	o->coz_i = (o->coz_i + 1u) % KK_OLC_SURE_N;
	if (o->coz_n < KK_OLC_SURE_N) o->coz_n++;
}

static inline void kk_olcum_e2e_ekle(struct kk_olcum *o, uint32_t e2e_u)
{
	if (e2e_u == 0 || e2e_u > 2000000u)
		return;
	o->e2e_us[o->e2e_i] = e2e_u;
	o->e2e_i = (o->e2e_i + 1u) % KK_OLC_SURE_N;
	if (o->e2e_n < KK_OLC_SURE_N) o->e2e_n++;
}

static inline void kk_olcum_rtp_ekle(struct kk_olcum *o, long long now_us)
{
	if (o->son_rtp_us > 0 && now_us >= o->son_rtp_us) {
		long long dt = now_us - o->son_rtp_us;
		if (dt < 500000LL) {
			if (o->son_rtp_dt_us > 0) {
				long long jit = dt - o->son_rtp_dt_us;
				if (jit < 0) jit = -jit;
				o->rtp_jit_us[o->rtp_jit_i] = (uint32_t)jit;
				o->rtp_jit_i = (o->rtp_jit_i + 1u) % KK_OLC_DT_N;
				if (o->rtp_jit_n < KK_OLC_DT_N) o->rtp_jit_n++;
			}
			o->son_rtp_dt_us = dt;
		}
	}
	o->son_rtp_us = now_us;
}

static int kk_u32_cmp(const void *a, const void *b)
{
	uint32_t va = *(const uint32_t *)a;
	uint32_t vb = *(const uint32_t *)b;
	return (va > vb) - (va < vb);
}

static inline void kk_yuzdelik_hesapla(const uint32_t *dizi, uint32_t n,
				       double *p50, double *p95, double *p99, double *maks)
{
	*p50 = *p95 = *p99 = *maks = 0.0;
	if (!n)
		return;
	uint32_t tmp[KK_OLC_DT_N];
	if (n > KK_OLC_DT_N) n = KK_OLC_DT_N;
	memcpy(tmp, dizi, n * sizeof(uint32_t));
	qsort(tmp, n, sizeof(uint32_t), kk_u32_cmp);
	*p50 = (double)tmp[(n * 50u) / 100u] / 1000.0;
	*p95 = (double)tmp[(n * 95u) / 100u >= n ? n - 1u : (n * 95u) / 100u] / 1000.0;
	*p99 = (double)tmp[(n * 99u) / 100u >= n ? n - 1u : (n * 99u) / 100u] / 1000.0;
	*maks = (double)tmp[n - 1u] / 1000.0;
}

static inline void kk_olcum_tampon_ekle(struct kk_olcum *o, uint32_t derinlik)
{
	o->tampon_top += derinlik;
	o->tampon_n++;
	if (derinlik > o->tampon_max)
		o->tampon_max = derinlik;
}

static inline void kk_olcum_oturum_gunluk_ekle(const char *yol, const char *satir)
{
	struct stat st;
	char yedek[320];
	int fd;

	if (!yol || !yol[0] || !satir || !satir[0])
		return;
	if (stat(yol, &st) == 0 && st.st_size >= 262144) {
		snprintf(yedek, sizeof(yedek), "%s.1", yol);
		rename(yol, yedek);
	}
	fd = open(yol, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
	if (fd < 0)
		return;
	size_t l = strlen(satir);
	ssize_t w = write(fd, satir, l);
	(void)w;
	close(fd);
}

static inline void kk_olcum_dosya_yaz(struct kk_olcum *o, int sim_mod, const char *iface,
				      const char *run_yol, const char *kal_yol,
				      const char *akicilik_ad, int perf_acik,
				      int w, int h, long long akis_ms,
				      unsigned long kare_coz, unsigned long kare_ciz, unsigned long dusen,
				      unsigned long rtp_pkt, unsigned long rtp_kayip,
				      unsigned long idr_istek, unsigned long idr_ok)
{
	double dt50, dt95, dt99, dtmax;
	double rj50, rj95, rj99, rjmax;
	double cz50, cz95, cz99, czmax;
	double ci50, ci95, ci99, cimax;
	double vb50, vb95, vb99, vbmax;
	double e250, e295, e299, e2max;
	char buf[2048];
	char g0[32] = "-", g4[32] = "-", f0[32] = "0", f4[32] = "0", yok_ms[32] = "-", yok_kip[32] = "-";
	unsigned long long s0 = 0, s1 = 0, s2 = 0, ds0 = 0, ds1 = 0, ds2 = 0;

	kk_yuzdelik_hesapla(o->dt_us, o->dt_n, &dt50, &dt95, &dt99, &dtmax);
	kk_yuzdelik_hesapla(o->rtp_jit_us, o->rtp_jit_n, &rj50, &rj95, &rj99, &rjmax);
	kk_yuzdelik_hesapla(o->coz_us, o->coz_n, &cz50, &cz95, &cz99, &czmax);
	kk_yuzdelik_hesapla(o->ciz_us, o->ciz_n, &ci50, &ci95, &ci99, &cimax);
	kk_yuzdelik_hesapla(o->vbl_us, o->vbl_n, &vb50, &vb95, &vb99, &vbmax);
	kk_yuzdelik_hesapla(o->e2e_us, o->e2e_n, &e250, &e295, &e299, &e2max);

	if (!sim_mod || getenv("KK_PERF_ZORLA")) {
		kk_sys_oku("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", g0, sizeof(g0));
		kk_sys_oku("/sys/devices/system/cpu/cpufreq/policy4/scaling_governor", g4, sizeof(g4));
		kk_sys_oku("/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq", f0, sizeof(f0));
		kk_sys_oku("/sys/devices/system/cpu/cpufreq/policy4/scaling_cur_freq", f4, sizeof(f4));
		kk_sys_oku("/sys/module/hi1102_plat/parameters/kk_m3b_kesme_yedek_ms", yok_ms, sizeof(yok_ms));
		kk_sys_oku("/sys/module/hi1102_plat/parameters/kk_m3b_yoklama_kip", yok_kip, sizeof(yok_kip));
		kk_cpuidle_oku(&s0, &s1, &s2);
		if (o->bas_alindi) {
			if (s0 >= o->bas_s0_us) ds0 = s0 - o->bas_s0_us;
			if (s1 >= o->bas_s1_us) ds1 = s1 - o->bas_s1_us;
			if (s2 >= o->bas_s2_us) ds2 = s2 - o->bas_s2_us;
		}
		kk_wifi_sinyal_oku(iface, &o->wifi_freq, &o->wifi_rssi);
	}
	double fps_coz = akis_ms > 0 ? ((double)kare_coz * 1000.0 / (double)akis_ms) : 0.0;
	double fps_ciz = akis_ms > 0 ? ((double)kare_ciz * 1000.0 / (double)akis_ms) : 0.0;
	double tampon_ort = o->tampon_n > 0 ? ((double)o->tampon_top / (double)o->tampon_n) : 0.0;

	snprintf(buf, sizeof(buf),
		 "akicilik=%s\nperf_kip=%d\nw=%d\nh=%d\nakis_ms=%lld\n"
		 "kare_coz=%lu\nkare_ciz=%lu\ndusen=%lu\nunderrun=%lu\nlfw_atla=%lu\nfps_coz=%.2f\nfps_ciz=%.2f\n"
		 "dt_ornek=%u\ndt_p50_ms=%.2f\ndt_p95_ms=%.2f\ndt_p99_ms=%.2f\ndt_max_ms=%.2f\n"
		 "rtp_pkt=%lu\nrtp_kayip=%lu\nrtp_jit_p50_ms=%.2f\nrtp_jit_p95_ms=%.2f\nrtp_jit_max_ms=%.2f\n"
		 "idr_istek=%lu\nidr_ok=%lu\n"
		 "coz_p50_ms=%.2f\ncoz_p95_ms=%.2f\ncoz_max_ms=%.2f\n"
		 "ciz_p50_ms=%.2f\nciz_p95_ms=%.2f\nciz_max_ms=%.2f\n"
		 "vbl_p50_ms=%.2f\nvbl_p95_ms=%.2f\nvbl_max_ms=%.2f\n"
		 "e2e_ornek=%u\ne2e_p50_ms=%.2f\ne2e_p95_ms=%.2f\ne2e_p99_ms=%.2f\ne2e_max_ms=%.2f\n"
		 "tampon_ort=%.2f\ntampon_max=%u\nlat_mgmt_destek=%d\nlat_mgmt_aktif=%d\nimlec_etkin=%d\nimlec_ms=%.2f\n"
		 "cpu_gov0=%s\ncpu_gov4=%s\ncpu_khz0=%s\ncpu_khz4=%s\n"
		 "cpu0_s0_ms=%.1f\ncpu0_s1_ms=%.1f\ncpu0_s2_ms=%.1f\n"
		 "wifi_yoklama_ms=%s\nwifi_yoklama_kip=%s\nwifi_freq_mhz=%d\nwifi_bant=%s\nwifi_rssi_dbm=%d\n",
		 akicilik_ad ? akicilik_ad : "hizli", perf_acik, w, h, akis_ms,
		 kare_coz, kare_ciz, dusen, o->underrun_say, o->lfw_atla_say, fps_coz, fps_ciz,
		 o->dt_n, dt50, dt95, dt99, dtmax,
		 rtp_pkt, rtp_kayip, rj50, rj95, rjmax,
		 idr_istek, idr_ok,
		 cz50, cz95, czmax,
		 ci50, ci95, cimax,
		 vb50, vb95, vbmax,
		 o->e2e_n, e250, e295, e299, e2max,
		 tampon_ort, o->tampon_max, o->lat_mgmt_destek, o->lat_mgmt_aktif,
		 o->imlec_etkin, o->imlec_ort_ms,
		 g0, g4, f0, f4,
		 (double)ds0 / 1000.0, (double)ds1 / 1000.0, (double)ds2 / 1000.0,
		 yok_ms, yok_kip, o->wifi_freq,
		 o->wifi_freq >= 4900 ? "5G" : (o->wifi_freq > 0 ? "2.4G" : "-"), o->wifi_rssi);
	(void)rj99; (void)cz99; (void)ci99; (void)vb99;

	if (run_yol && run_yol[0]) kk_atomic_yaz(run_yol, buf);
	if (kal_yol && kal_yol[0]) {
		const char *olog = getenv("KK_MICE_OTURUM_LOG");
		char ts[32] = "1970-01-01T00:00:00Z";
		char logsat[512];
		time_t simdi = time(NULL);
		struct tm tmb;

		kk_atomic_yaz(kal_yol, buf);
		if (gmtime_r(&simdi, &tmb))
			strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &tmb);
		snprintf(logsat, sizeof(logsat),
			 "ts=%s kip=%s mod=%dx%d sure_sn=%.1f kare=%lu/%lu dusen=%lu rtp_kayip=%lu "
			 "e2e_p50_ms=%.2f e2e_p95_ms=%.2f coz_p50_ms=%.2f ciz_p50_ms=%.2f vbl_p50_ms=%.2f "
			 "tampon_ort=%.2f tampon_max=%u lat_mgmt=%d/%d imlec=%d/%.2fms bant=%s rssi=%d\n",
			 ts, akicilik_ad ? akicilik_ad : "hizli", w, h, (double)akis_ms / 1000.0,
			 kare_ciz, kare_coz, dusen, rtp_kayip,
			 e250, e295, cz50, ci50, vb50,
			 tampon_ort, o->tampon_max, o->lat_mgmt_destek, o->lat_mgmt_aktif,
			 o->imlec_etkin, o->imlec_ort_ms,
			 o->wifi_freq >= 4900 ? "5G" : (o->wifi_freq > 0 ? "2.4G" : "-"),
			 o->wifi_rssi);
		kk_olcum_oturum_gunluk_ekle((olog && olog[0]) ? olog : "/var/log/kk-mice-oturum.log", logsat);
	}
}

static inline void kk_uibc_ozet_yaz(const struct kk_uibc_durum *u,
				    const char *run_yol, const char *kal_yol,
				    unsigned long panel_tik, long long akis_ms)
{
	char buf[1024];
	const char *m3 = kk_uibc_m3_satir(u->istendi);
	char m3_temiz[256];
	size_t ml = strlen(m3);
	while (ml > 0 && (m3[ml - 1] == '\r' || m3[ml - 1] == '\n')) ml--;
	if (ml >= sizeof(m3_temiz)) ml = sizeof(m3_temiz) - 1;
	memcpy(m3_temiz, m3, ml);
	m3_temiz[ml] = '\0';

	snprintf(buf, sizeof(buf),
		 "kip=%s\nm3_ilan=%s\nm4_yanit=%s\nm14_durum=%s\n"
		 "port=%u\nhidc=%d\nmt=%d\nfare=%d\nmouse_var=%d\nkbd=%d\n"
		 "desc_touch=%d\ndesc_kbd=%d\ndesc_mouse=%d\ntcp_bagli=%d\n"
		 "down=%lu\nmove=%lu\nup=%lu\nkey=%lu\nmedia=%lu\nmouse=%lu\nkenar=%lu\npanel_tik=%lu\nhata=%lu\nakis_ms=%lld\n",
		 kk_uibc_kip_ad(u->istendi), m3_temiz,
		 u->m4_ham[0] ? u->m4_ham : "yok",
		 u->m14_durum[0] ? u->m14_durum : "yok",
		 u->port, u->hidc, u->multitouch, u->hidc_fare, u->hidc_mouse_var, u->hidc_kbd,
		 u->hidc_desc_gitti, u->hidc_kbd_desc_gitti, u->hidc_mouse_desc_gitti,
		 (u->tcp_fd >= 0 && !u->baglaniyor) ? 1 : 0,
		 u->tx_down, u->tx_move, u->tx_up, u->tx_key, u->tx_media, u->tx_mouse,
		 u->kenar_red, panel_tik, u->tx_hata, akis_ms);

	if (run_yol && run_yol[0]) kk_atomic_yaz(run_yol, buf);
	if (kal_yol && kal_yol[0]) kk_atomic_yaz(kal_yol, buf);
}

/* --- B2: Performans kipi (yalniz Win+K oturumu surerken!) --- */
static inline void kk_perf_baslat_yap(struct kk_perf *p)
{
	memset(p, 0, sizeof(*p));
	p->dma_lat_fd = -1;
}

static inline void kk_perf_ac(struct kk_perf *p, int sim_mod)
{
	if (!p || p->devre_disi || p->acik)
		return;
	if (sim_mod && !getenv("KK_PERF_ZORLA"))
		return;
	int fd = open("/dev/cpu_dma_latency", O_RDWR | O_CLOEXEC);
	if (fd >= 0) {
		int32_t lat = 0;
		if (write(fd, &lat, sizeof(lat)) == (ssize_t)sizeof(lat))
			p->dma_lat_fd = fd;
		else
			close(fd);
	}
	kk_sys_oku("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", p->eski_min0, sizeof(p->eski_min0));
	kk_sys_oku("/sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq", p->eski_min4, sizeof(p->eski_min4));
	if (kk_sys_oku("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", p->eski_gov0, sizeof(p->eski_gov0)) == 0 &&
	    strcmp(p->eski_gov0, "performance") != 0) {
		if (kk_sys_yaz("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", "performance") == 0)
			p->gov0_yazildi = 1;
	}
	if (kk_sys_oku("/sys/devices/system/cpu/cpufreq/policy4/scaling_governor", p->eski_gov4, sizeof(p->eski_gov4)) == 0 &&
	    strcmp(p->eski_gov4, "performance") != 0) {
		if (kk_sys_yaz("/sys/devices/system/cpu/cpufreq/policy4/scaling_governor", "performance") == 0)
			p->gov4_yazildi = 1;
	}
	if (kk_sys_oku("/sys/module/hi1102_plat/parameters/kk_m3b_kesme_yedek_ms", p->eski_yoklama, sizeof(p->eski_yoklama)) == 0 &&
	    strcmp(p->eski_yoklama, "100") != 0) {
		if (kk_sys_yaz("/sys/module/hi1102_plat/parameters/kk_m3b_kesme_yedek_ms", "100") == 0)
			p->yoklama_yazildi = 1;
	}
	p->acik = 1;
	p->sicak_dusuruldu = 0;
	printf("E3_PERF durum=acik dma_qos=%d gov0=%d gov4=%d yoklama=%d\n",
	       p->dma_lat_fd >= 0 ? 1 : 0, p->gov0_yazildi, p->gov4_yazildi, p->yoklama_yazildi);
	fflush(stdout);
}

/* G159 devam: SoC >= 60 °C ise performance -> taban frekansi yukseltilmis schedutil (1152/1268 MHz) */
static inline void kk_perf_sicak_denetle(struct kk_perf *p, int soc_mc)
{
	if (!p || !p->acik || p->sicak_dusuruldu || soc_mc < 60000)
		return;
	if (p->gov0_yazildi)
		kk_sys_yaz("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", "schedutil");
	if (p->gov4_yazildi)
		kk_sys_yaz("/sys/devices/system/cpu/cpufreq/policy4/scaling_governor", "schedutil");
	if (kk_sys_yaz("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", "1152000") == 0)
		p->min0_yazildi = 1;
	if (kk_sys_yaz("/sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq", "1268000") == 0)
		p->min4_yazildi = 1;
	p->sicak_dusuruldu = 1;
	printf("E3_PERF durum=sicak_schedutil soc_mc=%d min0=%d min4=%d\n",
	       soc_mc, p->min0_yazildi, p->min4_yazildi);
	fflush(stdout);
}

static inline void kk_perf_kapat(struct kk_perf *p)
{
	if (!p || !p->acik)
		return;
	if (p->dma_lat_fd >= 0) {
		close(p->dma_lat_fd);
		p->dma_lat_fd = -1;
	}
	if (p->min0_yazildi && p->eski_min0[0]) {
		kk_sys_yaz("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", p->eski_min0);
		p->min0_yazildi = 0;
	}
	if (p->min4_yazildi && p->eski_min4[0]) {
		kk_sys_yaz("/sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq", p->eski_min4);
		p->min4_yazildi = 0;
	}
	if (p->gov0_yazildi && p->eski_gov0[0]) {
		kk_sys_yaz("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", p->eski_gov0);
		p->gov0_yazildi = 0;
	}
	if (p->gov4_yazildi && p->eski_gov4[0]) {
		kk_sys_yaz("/sys/devices/system/cpu/cpufreq/policy4/scaling_governor", p->eski_gov4);
		p->gov4_yazildi = 0;
	}
	if (p->yoklama_yazildi && p->eski_yoklama[0]) {
		kk_sys_yaz("/sys/module/hi1102_plat/parameters/kk_m3b_kesme_yedek_ms", p->eski_yoklama);
		p->yoklama_yazildi = 0;
	}
	p->acik = 0;
	p->sicak_dusuruldu = 0;
	printf("E3_PERF durum=kapali\n");
	fflush(stdout);
}

#endif /* KK_OLCUM_PERF_H */
