/* G159-B4: Cihaz ustu gercek Panfrost GPU/DRM Once (hizli+perf0) vs Sonra (akici+perf1)
 * patlamali 720p60 akis kiyas olcumu + SoC sicaklik izleme (GLIBC <= 2.34 guvenli).
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int soc_mc(void)
{
	char b[32];
	int fd = open("/sys/class/thermal/thermal_zone0/temp", O_RDONLY);
	if (fd < 0) return -1;
	ssize_t n = read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n <= 0) return -1;
	b[n] = '\0';
	int v = 0;
	for (ssize_t i = 0; i < n && b[i] >= '0' && b[i] <= '9'; i++)
		v = v * 10 + (b[i] - '0');
	return v;
}

static int tam_yaz(int fd, const void *b, size_t n)
{
	const uint8_t *p = (const uint8_t *)b;
	while (n > 0) {
		ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
		if (w <= 0) return -1;
		p += w; n -= (size_t)w;
	}
	return 0;
}

static int rtsp_oku_bir(int fd, char *rbuf, size_t *rn, size_t cap)
{
	for (;;) {
		rbuf[*rn] = '\0';
		char *hend = strstr(rbuf, "\r\n\r\n");
		if (hend) {
			size_t hlen = (size_t)(hend - rbuf) + 4u;
			size_t cl = 0;
			char *cp = strcasestr(rbuf, "Content-Length:");
			if (cp && cp < hend) {
				cp += 15;
				while (*cp == ' ' || *cp == '\t') cp++;
				while (*cp >= '0' && *cp <= '9') { cl = cl * 10u + (size_t)(*cp - '0'); cp++; }
			}
			if (*rn >= hlen + cl) {
				size_t tot = hlen + cl;
				memmove(rbuf, rbuf + tot, *rn - tot);
				*rn -= tot;
				return 0;
			}
		}
		if (*rn + 1 >= cap) return -1;
		ssize_t r = recv(fd, rbuf + *rn, cap - 1 - *rn, 0);
		if (r <= 0) return -1;
		*rn += (size_t)r;
	}
}

static int mice_gonder(int fd, uint8_t cmd, uint16_t rport)
{
	uint8_t b[32];
	size_t o = 4;
	if (cmd == 0x01) {
		const char ad[] = { 'P', 0, 'C', 0 };
		b[o++] = 0x00; b[o++] = 0; b[o++] = 4;
		memcpy(b + o, ad, 4); o += 4;
		b[o++] = 0x02; b[o++] = 0; b[o++] = 2;
		b[o++] = (uint8_t)(rport >> 8); b[o++] = (uint8_t)(rport & 0xff);
	}
	b[0] = (uint8_t)(o >> 8); b[1] = (uint8_t)(o & 0xff);
	b[2] = 0x01; b[3] = cmd;
	return tam_yaz(fd, b, o);
}

static int kosu_yap(const char *ad, const char *e3, const uint8_t *ts, size_t ts_n,
		    int akici, int perf_ac, const char *olc_yol, const char *log_yol)
{
	int srv = socket(AF_INET, SOCK_STREAM, 0), bir = 1;
	setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &bir, sizeof(bir));
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sa.sin_port = 0;
	if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(srv, 2) < 0) {
		perror("rtsp listen"); close(srv); return 1;
	}
	socklen_t sl = sizeof(sa);
	getsockname(srv, (struct sockaddr *)&sa, &sl);
	uint16_t rport = ntohs(sa.sin_port);

	unlink(olc_yol);
	int soc_bas = soc_mc(), soc_max = soc_bas;

	pid_t ep = fork();
	if (ep == 0) {
		setenv("KK_PERF_ZORLA", "1", 1);
		FILE *lf = fopen(log_yol, "w");
		if (lf) { dup2(fileno(lf), 1); dup2(fileno(lf), 2); fclose(lf); }
		if (perf_ac) {
			execl(e3, e3, "--sim-mdns", "25353", "--sim-ip", "127.0.0.1",
			      "--mice-port", "27250", "--rtp-port", "29000",
			      "--olcek", "sigdir", "--yon", "yatay_sag",
			      "--akicilik", akici ? "akici" : "hizli",
			      "--yanpanel", "acik", "--uibc",
			      "--olcum-dosya", olc_yol, "--sure", "25", (char *)NULL);
		} else {
			execl(e3, e3, "--sim-mdns", "25353", "--sim-ip", "127.0.0.1",
			      "--mice-port", "27250", "--rtp-port", "29000",
			      "--olcek", "sigdir", "--yon", "yatay_sag",
			      "--akicilik", akici ? "akici" : "hizli",
			      "--yanpanel", "acik", "--uibc", "--perf-yok",
			      "--olcum-dosya", olc_yol, "--sure", "25", (char *)NULL);
		}
		_exit(127);
	}

	int mfd = -1;
	for (int w = 0; w < 60; w++) {
		int p = socket(AF_INET, SOCK_STREAM, 0);
		struct sockaddr_in psa;
		memset(&psa, 0, sizeof(psa));
		psa.sin_family = AF_INET;
		psa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		psa.sin_port = htons(27250);
		if (connect(p, (struct sockaddr *)&psa, sizeof(psa)) == 0) {
			mfd = p;
			break;
		}
		close(p);
		usleep(100000);
	}
	if (mfd < 0) { fprintf(stderr, "%s: mice baglanamadi\n", ad); kill(ep, SIGTERM); waitpid(ep, NULL, 0); close(srv); return 1; }
	mice_gonder(mfd, 0x01, rport);

	int rfd = accept(srv, NULL, NULL);
	char rb[8192]; size_t rn = 0;
	const char *m1s = "OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nRequire: org.wfa.wfd1.0\r\n\r\n";
	tam_yaz(rfd, m1s, strlen(m1s));
	rtsp_oku_bir(rfd, rb, &rn, sizeof(rb));
	rtsp_oku_bir(rfd, rb, &rn, sizeof(rb)); /* M2 */
	const char *m2r = "RTSP/1.0 200 OK\r\nCSeq: 1\r\nPublic: org.wfa.wfd1.0\r\n\r\n";
	tam_yaz(rfd, m2r, strlen(m2r));
	const char *m3b = "wfd_video_formats\r\nwfd_client_rtp_ports\r\n";
	char m3full[256];
	snprintf(m3full, sizeof(m3full), "GET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 2\r\nContent-Type: text/parameters\r\nContent-Length: %zu\r\n\r\n%s", strlen(m3b), m3b);
	tam_yaz(rfd, m3full, strlen(m3full));
	rtsp_oku_bir(rfd, rb, &rn, sizeof(rb));
	const char *m4b = "wfd_video_formats: 00 00 01 04 00000040 00000000 00000000 00 0000 0000 00 none none\r\nwfd_presentation_URL: rtsp://127.0.0.1/wfd1.0/streamid=0 none\r\n";
	char m4full[512];
	snprintf(m4full, sizeof(m4full), "SET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 3\r\nContent-Type: text/parameters\r\nContent-Length: %zu\r\n\r\n%s", strlen(m4b), m4b);
	tam_yaz(rfd, m4full, strlen(m4full));
	rtsp_oku_bir(rfd, rb, &rn, sizeof(rb));
	const char *m5b = "wfd_trigger_method: SETUP\r\n";
	char m5full[256];
	snprintf(m5full, sizeof(m5full), "SET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 4\r\nContent-Type: text/parameters\r\nContent-Length: %zu\r\n\r\n%s", strlen(m5b), m5b);
	tam_yaz(rfd, m5full, strlen(m5full));
	rtsp_oku_bir(rfd, rb, &rn, sizeof(rb));
	rtsp_oku_bir(rfd, rb, &rn, sizeof(rb)); /* M6 */
	const char *m6r = "RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: 12345678\r\nTransport: RTP/AVP/UDP;unicast;client_port=29000\r\n\r\n";
	tam_yaz(rfd, m6r, strlen(m6r));
	rtsp_oku_bir(rfd, rb, &rn, sizeof(rb)); /* M7 */
	const char *m7r = "RTSP/1.0 200 OK\r\nCSeq: 3\r\nSession: 12345678\r\n\r\n";
	tam_yaz(rfd, m7r, strlen(m7r));

	/* Patlamali Wi-Fi 720p60 RTP gonderimi: t720p60.ts (240 kare) 2 tur (~8 sn, 480 kare),
	 * her 4 paketlik kisa patlama + 34 ms bekleme ile gercek Wi-Fi patlamasini taklit eder */
	int udp = socket(AF_INET, SOCK_DGRAM, 0);
	struct sockaddr_in dst;
	memset(&dst, 0, sizeof(dst));
	dst.sin_family = AF_INET;
	dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	dst.sin_port = htons(29000);
	uint16_t seq = 1;
	uint8_t pkt[12 + 188 * 7];
	int burst = 0;

	for (int tur = 0; tur < 2; tur++) {
		for (size_t off = 0; off + 188 <= ts_n; off += 188 * 7) {
			size_t chunk = ts_n - off;
			if (chunk > 188 * 7) chunk = 188 * 7;
			chunk = (chunk / 188) * 188;
			uint16_t s = seq++;
			uint32_t ts32 = (uint32_t)s * 900u;
			pkt[0] = 0x80; pkt[1] = 33;
			pkt[2] = (uint8_t)(s >> 8); pkt[3] = (uint8_t)(s & 0xff);
			pkt[4] = (uint8_t)(ts32 >> 24); pkt[5] = (uint8_t)(ts32 >> 16);
			pkt[6] = (uint8_t)(ts32 >> 8); pkt[7] = (uint8_t)(ts32 & 0xff);
			pkt[8] = 0x12; pkt[9] = 0x34; pkt[10] = 0x56; pkt[11] = 0x78;
			memcpy(pkt + 12, ts + off, chunk);
			(void)sendto(udp, pkt, 12 + chunk, 0, (struct sockaddr *)&dst, sizeof(dst));
			burst++;
			if (burst >= 14) {
				burst = 0;
				usleep(38000); /* gercek Wi-Fi patlama araligi */
				int t = soc_mc();
				if (t > soc_max) soc_max = t;
			}
		}
	}
	usleep(250000);
	int soc_son = soc_mc();
	if (soc_son > soc_max) soc_max = soc_son;

	mice_gonder(mfd, 0x02, 0);
	usleep(300000);
	close(udp); close(rfd); close(mfd); close(srv);
	kill(ep, SIGTERM);
	waitpid(ep, NULL, 0);

	printf("=== B4 %s: soc_bas=%.1fC soc_max=%.1fC soc_son=%.1fC ===\n",
	       ad, soc_bas / 1000.0, soc_max / 1000.0, soc_son / 1000.0);
	FILE *of = fopen(olc_yol, "r");
	if (of) {
		char ln[256];
		while (fgets(ln, sizeof(ln), of))
			fputs(ln, stdout);
		fclose(of);
	}
	return 0;
}

int main(int argc, char **argv)
{
	const char *e3 = argc > 1 ? argv[1] : "/usr/local/bin/kk-mice-e3-cihaz.sh";
	const char *ts_yol = argc > 2 ? argv[2] : "/tmp/g159/t720p60.ts";

	FILE *tf = fopen(ts_yol, "rb");
	if (!tf) { perror("ts"); return 1; }
	fseek(tf, 0, SEEK_END);
	long fz = ftell(tf);
	fseek(tf, 0, SEEK_SET);
	if (fz <= 0 || fz > 8 * 1024 * 1024) { fclose(tf); return 1; }
	uint8_t *buf = malloc((size_t)fz);
	size_t n = fread(buf, 1, (size_t)fz, tf);
	fclose(tf);
	n = (n / 188) * 188;

	int r1 = kosu_yap("ONCE_HIZLI_PERF0", e3, buf, n, 0, 0, "/tmp/g159/olcum-once.txt", "/tmp/g159/e3-once.log");
	sleep(2);
	int r2 = kosu_yap("SONRA_AKICI_PERF1", e3, buf, n, 1, 1, "/tmp/g159/olcum-sonra.txt", "/tmp/g159/e3-sonra.log");
	free(buf);
	return (r1 || r2) ? 1 : 0;
}
