/* kk-mice-e2 (G136): MS-MICE E2 kullanici alani arka plan araci (mDNS + TCP 7250 + RTSP M1-M7).
 * - Yalniz kendi adimiz icin mDNS duyurusu/yaniti (kara-kutu.local, Kara Kutu._display._tcp.local).
 * - MS-MICE TCP 7250 dinleyici (SOURCE_READY / STOP_PROJECTION; sifresiz E2).
 * - Wi-Fi Display v1.1 RTSP M1-M7 el sikismasi + RTP/UDP paket sayimi (goruntu cozme E3'te).
 * - Kural 22: hicbir MAC, IP, SSID, Windows bilgisayar adi veya Source ID gunluge basilmaz.
 * - GLIBC <= 2.36 guvenli (strtol/strtoull kullanmaz).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <poll.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <linux/if_packet.h>
#include <linux/if_ether.h>
#include "kk_mice_mdns.h"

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

static long long now_ms(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return (long long)tv.tv_sec * 1000LL + tv.tv_usec / 1000LL;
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

/* --- Yapilandirma ve durum --- */
struct mice_durum {
	const char *iface;
	int sim_mod;
	unsigned sim_mdns_port;
	unsigned mice_port;
	unsigned rtp_port;
	unsigned sure_sn;
	unsigned char wlan_ip[4];
	int ifidx;

	int mdns_fd;	/* AF_PACKET (cihaz) veya UDP (sim) */
	int unicast_fd;	/* QU yaniti icin UDP (yalniz cihaz) */
	int listen_fd;	/* TCP 7250 */
	int mice_fd;	/* aktif TCP 7250 istemcisi */
	int rtsp_fd;	/* aktif RTSP TCP baglantisi (Sink -> Source) */
	int rtp_fd;	/* yerel RTP/UDP dinleyici */

	struct in_addr peer_ip;
	int peer_ip_var;
	unsigned peer_rtsp_port;

	unsigned char mice_rx[2048];
	size_t mice_rx_n;

	char rtsp_rx[8192];
	size_t rtsp_rx_n;
	int rtsp_baglaniyor;
	int rtsp_cseq;
	int rtsp_m2_cseq;
	int rtsp_m6_cseq;
	int rtsp_m7_cseq;
	int rtsp_m8_cseq;
	int rtsp_akis;
	char rtsp_url[256];
	char rtsp_sess[128];

	/* hiz siniri (mDNS <= 2 yanit/sn) */
	long long mdns_tx_ts[2];
	unsigned mdns_tx_i;

	/* sayaclar (adres/kimlik yok) */
	unsigned long mdns_rx_sorgu;
	unsigned long mdns_tx_duyuru;
	unsigned long mdns_tx_yanit;
	unsigned long mdns_tx_veda;
	unsigned long mice_kabul;
	unsigned long mice_src_ready;
	unsigned long mice_stop;
	unsigned long mice_sec_red;
	unsigned long mice_err;
	unsigned long rtsp_m1, rtsp_m2, rtsp_m3, rtsp_m4, rtsp_m5, rtsp_m6, rtsp_m7, rtsp_m16, rtsp_teardown;
	unsigned long rtp_pkt, rtp_bayt;
};

static int mdns_hiz_izin(struct mice_durum *st)
{
	long long now = now_ms();
	int say = 0;

	for (int i = 0; i < 2; i++)
		if (st->mdns_tx_ts[i] && now - st->mdns_tx_ts[i] < 1000)
			say++;
	if (say >= 2)
		return 0;
	st->mdns_tx_ts[st->mdns_tx_i++ % 2] = now;
	return 1;
}

static int mdns_gonder_mcast(struct mice_durum *st, unsigned ttl, int tam_servis,
			     const struct sockaddr_in *sim_hedef)
{
	static const unsigned char MDNS_MAC[6] = { 0x01, 0x00, 0x5e, 0x00, 0x00, 0xfb };
	unsigned char ip[512];
	unsigned ipl = kk_mice_mdns_ipv4_uret(ip, sizeof(ip), st->wlan_ip, ttl, tam_servis);
	const char *vr;

	if (!ipl)
		return -1;
	vr = kk_mice_mdns_ipv4_dogrula(MDNS_MAC, ip, ipl, st->wlan_ip);
	if (vr) {
		printf("MDNS_HATA ic_dogrulama=%s\n", vr);
		fflush(stdout);
		return -1;
	}
	if (st->sim_mod) {
		if (!sim_hedef)
			return 0;
		/* Sim modunda yalniz DNS govdesini (ip + 28) UDP ile geri yollar */
		unsigned dlen = ipl - 28u;
		return sendto(st->mdns_fd, ip + 28u, dlen, 0,
			      (const struct sockaddr *)sim_hedef, sizeof(*sim_hedef)) == (ssize_t)dlen ? 0 : -1;
	}
	struct sockaddr_ll sll;
	memset(&sll, 0, sizeof(sll));
	sll.sll_family = AF_PACKET;
	sll.sll_protocol = htons(ETH_P_IP);
	sll.sll_ifindex = st->ifidx;
	sll.sll_halen = 6;
	memcpy(sll.sll_addr, MDNS_MAC, 6);
	return sendto(st->mdns_fd, ip, ipl, 0, (struct sockaddr *)&sll, sizeof(sll)) == (ssize_t)ipl ? 0 : -1;
}

static void mdns_sorgu_isle(struct mice_durum *st, const unsigned char *dns, unsigned dlen,
			    const struct sockaddr_in *kaynak)
{
	unsigned flags, qd, pos = 12u;
	int esl_tam = 0, esl_a = 0, qu_istek = 0;

	if (dlen < 12u)
		return;
	flags = kk_mdns_be16(dns + 2);
	if (flags & 0x8000u) /* yanit, sorgu degil */
		return;
	qd = kk_mdns_be16(dns + 4);
	if (qd == 0 || qd > 16u)
		return;
	for (unsigned i = 0; i < qd; i++) {
		char ad[64];
		unsigned qtype, qclass;

		if (kk_mice_dns_ad_oku(dns, dlen, &pos, ad, sizeof(ad)) < 0)
			return;
		if (pos + 4u > dlen)
			return;
		qtype = kk_mdns_be16(dns + pos);
		qclass = kk_mdns_be16(dns + pos + 2);
		pos += 4u;
		if ((qclass & 0x7fffu) != 1u && (qclass & 0x7fffu) != 255u)
			continue;
		if (qclass & 0x8000u)
			qu_istek = 1;
		if (kk_mdns_ad_esit(ad, KK_MICE_MDNS_SVC) || kk_mdns_ad_esit(ad, KK_MICE_MDNS_INST)) {
			if (qtype == 12u || qtype == 33u || qtype == 16u || qtype == 255u)
				esl_tam = 1;
		} else if (kk_mdns_ad_esit(ad, KK_MICE_MDNS_HOST)) {
			if (qtype == 1u || qtype == 255u)
				esl_a = 1;
		}
	}
	if (!esl_tam && !esl_a)
		return;
	st->mdns_rx_sorgu++;
	if (!mdns_hiz_izin(st))
		return;
	if (!st->sim_mod && qu_istek && kaynak && st->unicast_fd >= 0) {
		unsigned char dns_out[484];
		unsigned olen = kk_mice_mdns_dns_uret(dns_out, sizeof(dns_out), st->wlan_ip, 120u, esl_tam);
		if (olen > 0 && sendto(st->unicast_fd, dns_out, olen, 0,
				       (const struct sockaddr *)kaynak, sizeof(*kaynak)) == (ssize_t)olen) {
			st->mdns_tx_yanit++;
			printf("MDNS_OLAY yanit=unicast tam=%d boy=%u\n", esl_tam, olen);
			fflush(stdout);
			return;
		}
	}
	if (mdns_gonder_mcast(st, 120u, esl_tam, st->sim_mod ? kaynak : NULL) == 0) {
		st->mdns_tx_yanit++;
		printf("MDNS_OLAY yanit=%s tam=%d\n", st->sim_mod ? "sim" : "mcast", esl_tam);
		fflush(stdout);
	}
}

static void mdns_oku(struct mice_durum *st)
{
	unsigned char b[2048];
	if (st->sim_mod) {
		struct sockaddr_in from;
		socklen_t fl = sizeof(from);
		int r = (int)recvfrom(st->mdns_fd, b, sizeof(b), 0, (struct sockaddr *)&from, &fl);
		if (r >= 12)
			mdns_sorgu_isle(st, b, (unsigned)r, &from);
		return;
	}
	struct sockaddr_ll from;
	socklen_t fl = sizeof(from);
	int r = (int)recvfrom(st->mdns_fd, b, sizeof(b), 0, (struct sockaddr *)&from, &fl);
	if (r < 40 || from.sll_pkttype == PACKET_OUTGOING)
		return;
	if ((b[0] >> 4) != 4)
		return;
	unsigned ihl = (unsigned)(b[0] & 0x0fu) * 4u;
	if (ihl < 20u || (unsigned)r < ihl + 20u || b[9] != 17u)
		return;
	unsigned dport = kk_mdns_be16(b + ihl + 2u);
	unsigned sport = kk_mdns_be16(b + ihl);
	if (dport != KK_MICE_MDNS_PORT)
		return;
	unsigned ulen = kk_mdns_be16(b + ihl + 4u);
	if (ulen < 20u || ihl + ulen > (unsigned)r)
		return;
	struct sockaddr_in src;
	memset(&src, 0, sizeof(src));
	src.sin_family = AF_INET;
	src.sin_port = htons((uint16_t)sport);
	memcpy(&src.sin_addr, b + 12, 4);
	mdns_sorgu_isle(st, b + ihl + 8u, ulen - 8u, &src);
}

/* --- RTSP yardimcilari --- */
static void rtsp_kapat(struct mice_durum *st)
{
	if (st->rtsp_fd >= 0) {
		close(st->rtsp_fd);
		st->rtsp_fd = -1;
	}
	st->rtsp_rx_n = 0;
	st->rtsp_baglaniyor = 0;
	st->rtsp_akis = 0;
	st->rtsp_m2_cseq = st->rtsp_m6_cseq = st->rtsp_m7_cseq = st->rtsp_m8_cseq = 0;
	st->rtsp_url[0] = '\0';
	st->rtsp_sess[0] = '\0';
}

static int rtsp_baslat(struct mice_durum *st)
{
	struct sockaddr_in dst;
	int fd, rc;

	rtsp_kapat(st);
	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	nb_yap(fd);
	memset(&dst, 0, sizeof(dst));
	dst.sin_family = AF_INET;
	dst.sin_addr = st->peer_ip;
	dst.sin_port = htons((uint16_t)st->peer_rtsp_port);
	rc = connect(fd, (struct sockaddr *)&dst, sizeof(dst));
	if (rc < 0 && errno != EINPROGRESS) {
		close(fd);
		return -1;
	}
	st->rtsp_fd = fd;
	st->rtsp_baglaniyor = (rc < 0);
	st->rtsp_cseq = 1;
	printf("RTSP_OLAY baglan port=%u bekleyen=%d\n", st->peer_rtsp_port, st->rtsp_baglaniyor);
	fflush(stdout);
	return 0;
}

static const char *baslik_bul(const char *hdr, const char *ad, char *out, size_t max_len)
{
	size_t alen = strlen(ad);
	const char *p = hdr;

	while (*p) {
		const char *eol = strstr(p, "\r\n");
		size_t llen = eol ? (size_t)(eol - p) : strlen(p);
		if (llen >= alen && strncasecmp(p, ad, alen) == 0 && p[alen] == ':') {
			const char *v = p + alen + 1;
			while (v < p + llen && (*v == ' ' || *v == '\t')) v++;
			size_t vl = (size_t)((p + llen) - v);
			if (vl >= max_len) vl = max_len - 1;
			memcpy(out, v, vl);
			out[vl] = '\0';
			return out;
		}
		if (!eol) break;
		p = eol + 2;
	}
	return NULL;
}

static int rtsp_m2_gonder(struct mice_durum *st)
{
	char msg[256];
	int cseq = st->rtsp_cseq++;
	int n = snprintf(msg, sizeof(msg),
			 "OPTIONS * RTSP/1.0\r\n"
			 "CSeq: %d\r\n"
			 "Require: org.wfa.wfd1.0\r\n\r\n", cseq);
	st->rtsp_m2_cseq = cseq;
	printf("RTSP_TX M2 OPTIONS cseq=%d\n", cseq);
	fflush(stdout);
	return tam_yaz(st->rtsp_fd, msg, (size_t)n);
}

static int rtsp_m6_gonder(struct mice_durum *st)
{
	char msg[512];
	const char *url = st->rtsp_url[0] ? st->rtsp_url : "rtsp://localhost/wfd1.0/streamid=0";
	int cseq = st->rtsp_cseq++;
	int n = snprintf(msg, sizeof(msg),
			 "SETUP %s RTSP/1.0\r\n"
			 "CSeq: %d\r\n"
			 "Transport: RTP/AVP/UDP;unicast;client_port=%u\r\n\r\n",
			 url, cseq, st->rtp_port);
	st->rtsp_m6_cseq = cseq;
	printf("RTSP_TX M6 SETUP cseq=%d rtp_port=%u\n", cseq, st->rtp_port);
	fflush(stdout);
	return tam_yaz(st->rtsp_fd, msg, (size_t)n);
}

static int rtsp_m7_gonder(struct mice_durum *st)
{
	char msg[512];
	const char *url = st->rtsp_url[0] ? st->rtsp_url : "rtsp://localhost/wfd1.0/streamid=0";
	int cseq = st->rtsp_cseq++;
	int n = snprintf(msg, sizeof(msg),
			 "PLAY %s RTSP/1.0\r\n"
			 "CSeq: %d\r\n"
			 "Session: %s\r\n\r\n",
			 url, cseq, st->rtsp_sess);
	st->rtsp_m7_cseq = cseq;
	printf("RTSP_TX M7 PLAY cseq=%d\n", cseq);
	fflush(stdout);
	return tam_yaz(st->rtsp_fd, msg, (size_t)n);
}

static int rtsp_teardown_gonder(struct mice_durum *st)
{
	char msg[512];
	const char *url = st->rtsp_url[0] ? st->rtsp_url : "rtsp://localhost/wfd1.0/streamid=0";
	int cseq = st->rtsp_cseq++;
	int n = snprintf(msg, sizeof(msg),
			 "TEARDOWN %s RTSP/1.0\r\n"
			 "CSeq: %d\r\n"
			 "Session: %s\r\n\r\n",
			 url, cseq, st->rtsp_sess[0] ? st->rtsp_sess : "0");
	st->rtsp_m8_cseq = cseq;
	st->rtsp_teardown++;
	printf("RTSP_TX M8 TEARDOWN cseq=%d\n", cseq);
	fflush(stdout);
	return tam_yaz(st->rtsp_fd, msg, (size_t)n);
}

static void rtsp_m3_govde_uret(struct mice_durum *st, const char *req_body, char *out, size_t max_len)
{
	size_t o = 0;
	const char *p = req_body;

	out[0] = '\0';
	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t l = nl ? (size_t)(nl - p) : strlen(p);
		while (l > 0 && (p[l - 1] == '\r' || p[l - 1] == ' ' || p[l - 1] == '\t')) l--;
		while (l > 0 && (*p == ' ' || *p == '\t')) { p++; l--; }
		if (l > 0 && o + 128 < max_len) {
			if (l == 17 && !strncmp(p, "wfd_video_formats", 17))
				o += (size_t)snprintf(out + o, max_len - o,
					"wfd_video_formats: 28 00 01 02 00000021 00000000 00000000 00 0000 0000 00 none none\r\n");
			else if (l == 16 && !strncmp(p, "wfd_audio_codecs", 16))
				o += (size_t)snprintf(out + o, max_len - o, "wfd_audio_codecs: none\r\n");
			else if (l == 20 && !strncmp(p, "wfd_client_rtp_ports", 20))
				o += (size_t)snprintf(out + o, max_len - o,
					"wfd_client_rtp_ports: RTP/AVP/UDP;unicast %u 0 mode=play\r\n", st->rtp_port);
			else if (l == 22 && !strncmp(p, "wfd_content_protection", 22))
				o += (size_t)snprintf(out + o, max_len - o, "wfd_content_protection: none\r\n");
			else if (l == 19 && !strncmp(p, "wfd_uibc_capability", 19))
				o += (size_t)snprintf(out + o, max_len - o, "wfd_uibc_capability: none\r\n");
			else if (l == 16 && !strncmp(p, "wfd_coupled_sink", 16))
				o += (size_t)snprintf(out + o, max_len - o, "wfd_coupled_sink: none\r\n");
			else if (l == 16 && !strncmp(p, "wfd_display_edid", 16))
				o += (size_t)snprintf(out + o, max_len - o, "wfd_display_edid: none\r\n");
			else if (l == 29 && !strncmp(p, "wfd_standby_resume_capability", 29))
				o += (size_t)snprintf(out + o, max_len - o, "wfd_standby_resume_capability: none\r\n");
			else if (l == 20 && !strncmp(p, "wfd_3d_video_formats", 20))
				o += (size_t)snprintf(out + o, max_len - o, "wfd_3d_video_formats: none\r\n");
			else if (l == 7 && !strncmp(p, "wfd_I2C", 7))
				o += (size_t)snprintf(out + o, max_len - o, "wfd_I2C: none\r\n");
			else if (l == 18 && !strncmp(p, "wfd_connector_type", 18))
				o += (size_t)snprintf(out + o, max_len - o, "wfd_connector_type: 05\r\n");
		}
		if (!nl) break;
		p = nl + 1;
	}
}

static void rtsp_mesaj_isle(struct mice_durum *st, const char *hdr, const char *body)
{
	char cseq_s[32] = { 0 }, sess_s[128] = { 0 };
	int cseq = 0;

	if (baslik_bul(hdr, "CSeq", cseq_s, sizeof(cseq_s)))
		cseq = (int)parse_u32(cseq_s);

	if (!strncmp(hdr, "RTSP/1.0 ", 9)) {
		int kod = (int)parse_u32(hdr + 9);
		if (cseq == st->rtsp_m2_cseq && st->rtsp_m2_cseq > 0) {
			st->rtsp_m2++;
			printf("RTSP_RX M2_YANIT kod=%d cseq=%d\n", kod, cseq);
			fflush(stdout);
		} else if (cseq == st->rtsp_m6_cseq && st->rtsp_m6_cseq > 0) {
			st->rtsp_m6++;
			if (baslik_bul(hdr, "Session", sess_s, sizeof(sess_s))) {
				char *sc = strchr(sess_s, ';');
				if (sc) *sc = '\0';
				strncpy(st->rtsp_sess, sess_s, sizeof(st->rtsp_sess) - 1);
				st->rtsp_sess[sizeof(st->rtsp_sess) - 1] = '\0';
			}
			printf("RTSP_RX M6_YANIT kod=%d cseq=%d sess_len=%zu\n", kod, cseq, strlen(st->rtsp_sess));
			fflush(stdout);
			if (kod == 200 && st->rtsp_sess[0])
				rtsp_m7_gonder(st);
		} else if (cseq == st->rtsp_m7_cseq && st->rtsp_m7_cseq > 0) {
			st->rtsp_m7++;
			printf("RTSP_RX M7_YANIT kod=%d cseq=%d\n", kod, cseq);
			if (kod == 200) {
				st->rtsp_akis = 1;
				printf("RTSP_DURUM=AKIS rtp_port=%u\n", st->rtp_port);
			}
			fflush(stdout);
		} else if (cseq == st->rtsp_m8_cseq && st->rtsp_m8_cseq > 0) {
			printf("RTSP_RX M8_YANIT kod=%d cseq=%d\n", kod, cseq);
			fflush(stdout);
			rtsp_kapat(st);
		}
		return;
	}

	if (!strncmp(hdr, "OPTIONS ", 8)) {
		char rsp[256];
		int n = snprintf(rsp, sizeof(rsp),
				 "RTSP/1.0 200 OK\r\n"
				 "CSeq: %d\r\n"
				 "Public: org.wfa.wfd1.0, SETUP, TEARDOWN, PLAY, PAUSE, GET_PARAMETER, SET_PARAMETER\r\n\r\n",
				 cseq);
		st->rtsp_m1++;
		printf("RTSP_RX M1 OPTIONS cseq=%d\n", cseq);
		fflush(stdout);
		tam_yaz(st->rtsp_fd, rsp, (size_t)n);
		rtsp_m2_gonder(st);
	} else if (!strncmp(hdr, "GET_PARAMETER ", 14)) {
		char rsp_body[2048], rsp_hdr[256];
		if (!body[0]) {
			int n = snprintf(rsp_hdr, sizeof(rsp_hdr), "RTSP/1.0 200 OK\r\nCSeq: %d\r\n\r\n", cseq);
			st->rtsp_m16++;
			printf("RTSP_RX M16 KEEPALIVE cseq=%d\n", cseq);
			fflush(stdout);
			tam_yaz(st->rtsp_fd, rsp_hdr, (size_t)n);
		} else {
			rtsp_m3_govde_uret(st, body, rsp_body, sizeof(rsp_body));
			size_t bl = strlen(rsp_body);
			int n = snprintf(rsp_hdr, sizeof(rsp_hdr),
					 "RTSP/1.0 200 OK\r\n"
					 "CSeq: %d\r\n"
					 "Content-Type: text/parameters\r\n"
					 "Content-Length: %zu\r\n\r\n",
					 cseq, bl);
			st->rtsp_m3++;
			printf("RTSP_RX M3 GET_PARAMETER cseq=%d yanit_boy=%zu\n", cseq, bl);
			fflush(stdout);
			tam_yaz(st->rtsp_fd, rsp_hdr, (size_t)n);
			if (bl > 0)
				tam_yaz(st->rtsp_fd, rsp_body, bl);
		}
	} else if (!strncmp(hdr, "SET_PARAMETER ", 14)) {
		char rsp[128];
		int n = snprintf(rsp, sizeof(rsp), "RTSP/1.0 200 OK\r\nCSeq: %d\r\n\r\n", cseq);
		int trig_setup = 0, trig_teardown = 0;
		const char *pu = strstr(body, "wfd_presentation_URL:");

		if (pu) {
			pu += 21;
			while (*pu == ' ' || *pu == '\t') pu++;
			size_t ul = 0;
			while (pu[ul] && pu[ul] != ' ' && pu[ul] != '\r' && pu[ul] != '\n' && ul + 1 < sizeof(st->rtsp_url))
				ul++;
			if (ul > 7 && !strncmp(pu, "rtsp://", 7)) {
				memcpy(st->rtsp_url, pu, ul);
				st->rtsp_url[ul] = '\0';
			}
		}
		if (strstr(body, "wfd_trigger_method: SETUP") || strstr(body, "wfd_trigger_method:SETUP"))
			trig_setup = 1;
		else if (strstr(body, "wfd_trigger_method: TEARDOWN") || strstr(body, "wfd_trigger_method:TEARDOWN"))
			trig_teardown = 1;

		tam_yaz(st->rtsp_fd, rsp, (size_t)n);
		if (trig_setup) {
			st->rtsp_m5++;
			printf("RTSP_RX M5 TRIGGER_SETUP cseq=%d\n", cseq);
			fflush(stdout);
			rtsp_m6_gonder(st);
		} else if (trig_teardown) {
			printf("RTSP_RX M8 TRIGGER_TEARDOWN cseq=%d\n", cseq);
			fflush(stdout);
			rtsp_teardown_gonder(st);
		} else {
			st->rtsp_m4++;
			printf("RTSP_RX M4 SET_PARAMETER cseq=%d url_var=%d\n", cseq, st->rtsp_url[0] != 0);
			fflush(stdout);
		}
	}
}

static void rtsp_oku(struct mice_durum *st)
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

		if (!sep)
			break;
		hlen = (size_t)(sep - st->rtsp_rx) + 4u;
		if (hlen >= sizeof(hdr)) {
			rtsp_kapat(st);
			break;
		}
		memcpy(hdr, st->rtsp_rx, hlen);
		hdr[hlen] = '\0';
		if (baslik_bul(hdr, "Content-Length", cl_s, sizeof(cl_s)))
			clen = parse_u32(cl_s);
		if (clen >= sizeof(body)) {
			rtsp_kapat(st);
			break;
		}
		tot = hlen + clen;
		if (st->rtsp_rx_n < tot)
			break;
		memcpy(body, st->rtsp_rx + hlen, clen);
		body[clen] = '\0';
		memmove(st->rtsp_rx, st->rtsp_rx + tot, st->rtsp_rx_n - tot);
		st->rtsp_rx_n -= tot;
		st->rtsp_rx[st->rtsp_rx_n] = '\0';
		rtsp_mesaj_isle(st, hdr, body);
	}
}

/* --- MS-MICE TCP 7250 ([MS-MICE] 2.2) --- */
static void mice_istemci_kapat(struct mice_durum *st)
{
	if (st->mice_fd >= 0) {
		close(st->mice_fd);
		st->mice_fd = -1;
	}
	st->mice_rx_n = 0;
}

static void mice_mesaj_isle(struct mice_durum *st, const unsigned char *m, unsigned sz)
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
		if (pos + 3u > sz) {
			st->mice_err++;
			printf("MICE_HATA tlv_kesik\n");
			fflush(stdout);
			mice_istemci_kapat(st);
			return;
		}
		t = m[pos];
		tl = kk_mdns_be16(m + pos + 1u);
		pos += 3u;
		if (tl == 0 || pos + tl > sz) {
			st->mice_err++;
			printf("MICE_HATA tlv_boy=%u\n", tl);
			fflush(stdout);
			mice_istemci_kapat(st);
			return;
		}
		if (t == 0x00u) {
			if (tl > 520u || (tl & 1u)) {
				st->mice_err++;
				printf("MICE_HATA friendly_name_boy=%u\n", tl);
				fflush(stdout);
				mice_istemci_kapat(st);
				return;
			}
			fn_len = (int)tl; /* Kural 22: metin basilmaz */
		} else if (t == 0x02u) {
			if (tl != 2u) {
				st->mice_err++;
				printf("MICE_HATA rtsp_port_boy=%u\n", tl);
				fflush(stdout);
				mice_istemci_kapat(st);
				return;
			}
			rtsp_port = kk_mdns_be16(m + pos);
			if (rtsp_port == 0) {
				st->mice_err++;
				mice_istemci_kapat(st);
				return;
			}
			rport_var = 1;
		} else if (t == 0x03u) {
			if (tl != 16u) {
				st->mice_err++;
				printf("MICE_HATA source_id_boy=%u\n", tl);
				fflush(stdout);
				mice_istemci_kapat(st);
				return;
			}
			sid_len = (int)tl; /* Kural 22: GUID basilmaz */
		}
		pos += tl;
	}

	if (cmd == 0x01u) { /* SOURCE_READY */
		st->mice_src_ready++;
		st->peer_rtsp_port = rtsp_port;
		printf("MICE_OLAY cmd=SOURCE_READY boy=%u rtsp_port=%u port_tlv=%d fn_boy=%d sid_boy=%d\n",
		       sz, rtsp_port, rport_var, fn_len, sid_len);
		fflush(stdout);
		if (st->peer_ip_var)
			rtsp_baslat(st);
	} else if (cmd == 0x02u) { /* STOP_PROJECTION */
		st->mice_stop++;
		printf("MICE_OLAY cmd=STOP_PROJECTION boy=%u\n", sz);
		fflush(stdout);
		if (st->rtsp_fd >= 0 && st->rtsp_akis)
			rtsp_teardown_gonder(st);
		else
			rtsp_kapat(st);
		mice_istemci_kapat(st);
	} else if (cmd == 0x03u || cmd == 0x04u) { /* SECURITY_HANDSHAKE / SESSION_REQUEST */
		st->mice_sec_red++;
		printf("MICE_OLAY cmd=0x%02x boy=%u sonuc=sifresiz_e2_red\n", cmd, sz);
		fflush(stdout);
		mice_istemci_kapat(st);
	} else {
		st->mice_err++;
		printf("MICE_HATA bilinmeyen_cmd=0x%02x boy=%u\n", cmd, sz);
		fflush(stdout);
		mice_istemci_kapat(st);
	}
}

static void mice_oku(struct mice_durum *st)
{
	if (st->mice_rx_n >= sizeof(st->mice_rx)) {
		st->mice_err++;
		mice_istemci_kapat(st);
		return;
	}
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
		if (sz < 4u || sz > 1024u) {
			st->mice_err++;
			printf("MICE_HATA gecersiz_boy=%u\n", sz);
			fflush(stdout);
			mice_istemci_kapat(st);
			return;
		}
		if (st->mice_rx_n < sz)
			break;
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

static int udp_dinle_ac(unsigned port, int loopback_yalniz)
{
	struct sockaddr_in sa;
	int fd = socket(AF_INET, SOCK_DGRAM, 0), bir = 1;

	if (fd < 0) return -1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &bir, sizeof(bir));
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

int main(int argc, char **argv)
{
	struct mice_durum st;
	long long bas_ms, son_duyuru_ms = 0;
	int duyuru_say = 0;

	memset(&st, 0, sizeof(st));
	st.iface = "wlan0";
	st.mice_port = KK_MICE_TCP_PORT;
	st.rtp_port = 19000u;
	st.sure_sn = 600u;
	st.mdns_fd = st.unicast_fd = st.listen_fd = st.mice_fd = st.rtsp_fd = st.rtp_fd = -1;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--iface") && i + 1 < argc) st.iface = argv[++i];
		else if (!strcmp(argv[i], "--mice-port") && i + 1 < argc) st.mice_port = parse_u32(argv[++i]);
		else if (!strcmp(argv[i], "--rtp-port") && i + 1 < argc) st.rtp_port = parse_u32(argv[++i]);
		else if (!strcmp(argv[i], "--sure") && i + 1 < argc) st.sure_sn = parse_u32(argv[++i]);
		else if (!strcmp(argv[i], "--sim-mdns") && i + 1 < argc) { st.sim_mod = 1; st.sim_mdns_port = parse_u32(argv[++i]); }
		else if (!strcmp(argv[i], "--sim-ip") && i + 1 < argc) {
			if (parse_ipv4(argv[++i], st.wlan_ip) < 0) { printf("HATA: --sim-ip\n"); return 64; }
		} else {
			printf("kullanim: %s [--iface wlan0] [--mice-port 7250] [--rtp-port 19000] [--sure 600] [--sim-mdns P --sim-ip A.B.C.D]\n", argv[0]);
			return 64;
		}
	}

	signal(SIGTERM, sig_yakala);
	signal(SIGINT, sig_yakala);
	signal(SIGPIPE, SIG_IGN);

	if (st.sim_mod) {
		if (!st.wlan_ip[0]) { st.wlan_ip[0] = 127; st.wlan_ip[3] = 1; }
		st.mdns_fd = udp_dinle_ac(st.sim_mdns_port, 1);
		if (st.mdns_fd < 0) { perror("sim-mdns"); return 1; }
	} else {
		struct sockaddr_ll sll;
		struct ifreq ifr;

		st.ifidx = (int)if_nametoindex(st.iface);
		if (!st.ifidx) { printf("HATA: arayuz yok\n"); return 1; }
		st.mdns_fd = socket(AF_PACKET, SOCK_DGRAM, htons(ETH_P_IP));
		if (st.mdns_fd < 0) { perror("af_packet"); return 1; }
		memset(&ifr, 0, sizeof(ifr));
		strncpy(ifr.ifr_name, st.iface, IFNAMSIZ - 1);
		if (ioctl(st.mdns_fd, SIOCGIFADDR, &ifr) < 0) { perror("SIOCGIFADDR"); return 1; }
		memcpy(st.wlan_ip, &((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr, 4);
		memset(&sll, 0, sizeof(sll));
		sll.sll_family = AF_PACKET;
		sll.sll_protocol = htons(ETH_P_IP);
		sll.sll_ifindex = st.ifidx;
		if (bind(st.mdns_fd, (struct sockaddr *)&sll, sizeof(sll)) < 0) { perror("bind af_packet"); return 1; }
		nb_yap(st.mdns_fd);
		st.unicast_fd = udp_dinle_ac(0, 0);
	}

	st.listen_fd = tcp_dinle_ac(st.mice_port, st.sim_mod);
	if (st.listen_fd < 0) { perror("listen 7250"); return 1; }
	st.rtp_fd = udp_dinle_ac(st.rtp_port, st.sim_mod);
	if (st.rtp_fd < 0) { perror("rtp udp"); return 1; }

	printf("E2_HAZIR kip=%s mice_port=%u rtp_port=%u sure=%u\n",
	       st.sim_mod ? "sim" : "cihaz", st.mice_port, st.rtp_port, st.sure_sn);
	fflush(stdout);

	bas_ms = now_ms();
	while (!dur_istek) {
		long long now = now_ms();
		if (st.sure_sn && (now - bas_ms) >= (long long)st.sure_sn * 1000LL)
			break;

		/* Cihaz kipinde baslangicta 2 duyuru (t=0 ve t=1 sn) */
		if (!st.sim_mod && duyuru_say < 2 && (duyuru_say == 0 || now - son_duyuru_ms >= 1000)) {
			if (mdns_gonder_mcast(&st, 120u, 1, NULL) == 0) {
				st.mdns_tx_duyuru++;
				printf("MDNS_OLAY duyuru=#%d\n", duyuru_say + 1);
				fflush(stdout);
			}
			duyuru_say++;
			son_duyuru_ms = now;
		}

		struct pollfd pf[5];
		int nf = 0, i_mdns = -1, i_lst = -1, i_mice = -1, i_rtsp = -1, i_rtp = -1;

		i_mdns = nf; pf[nf].fd = st.mdns_fd; pf[nf].events = POLLIN; pf[nf++].revents = 0;
		i_lst = nf; pf[nf].fd = st.listen_fd; pf[nf].events = POLLIN; pf[nf++].revents = 0;
		i_rtp = nf; pf[nf].fd = st.rtp_fd; pf[nf].events = POLLIN; pf[nf++].revents = 0;
		if (st.mice_fd >= 0) {
			i_mice = nf; pf[nf].fd = st.mice_fd; pf[nf].events = POLLIN; pf[nf++].revents = 0;
		}
		if (st.rtsp_fd >= 0) {
			i_rtsp = nf; pf[nf].fd = st.rtsp_fd;
			pf[nf].events = st.rtsp_baglaniyor ? POLLOUT : POLLIN;
			pf[nf++].revents = 0;
		}

		int pr = poll(pf, (nfds_t)nf, 200);
		if (pr <= 0)
			continue;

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

		if (pf[i_rtp].revents & POLLIN) {
			unsigned char rbuf[2048];
			ssize_t r = recv(st.rtp_fd, rbuf, sizeof(rbuf), 0);
			if (r > 0) {
				st.rtp_pkt++;
				st.rtp_bayt += (unsigned long)r;
			}
		}
	}

	/* Kapanista cihaz kipinde mDNS TTL=0 veda */
	if (!st.sim_mod && st.mdns_fd >= 0) {
		if (mdns_gonder_mcast(&st, 0u, 1, NULL) == 0)
			st.mdns_tx_veda++;
	}
	rtsp_kapat(&st);
	mice_istemci_kapat(&st);
	if (st.rtp_fd >= 0) close(st.rtp_fd);
	if (st.listen_fd >= 0) close(st.listen_fd);
	if (st.unicast_fd >= 0) close(st.unicast_fd);
	if (st.mdns_fd >= 0) close(st.mdns_fd);

	printf("E2_OZET mdns_sorgu=%lu mdns_duyuru=%lu mdns_yanit=%lu mdns_veda=%lu mice_kabul=%lu src_ready=%lu stop=%lu sec_red=%lu mice_err=%lu rtsp_m1=%lu m2=%lu m3=%lu m4=%lu m5=%lu m6=%lu m7=%lu m16=%lu td=%lu rtp_pkt=%lu rtp_bayt=%lu\n",
	       st.mdns_rx_sorgu, st.mdns_tx_duyuru, st.mdns_tx_yanit, st.mdns_tx_veda,
	       st.mice_kabul, st.mice_src_ready, st.mice_stop, st.mice_sec_red, st.mice_err,
	       st.rtsp_m1, st.rtsp_m2, st.rtsp_m3, st.rtsp_m4, st.rtsp_m5, st.rtsp_m6, st.rtsp_m7,
	       st.rtsp_m16, st.rtsp_teardown, st.rtp_pkt, st.rtp_bayt);
	fflush(stdout);
	return 0;
}
