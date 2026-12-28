/*
 * kk-pc-izle.c — Kara Kutu Bilgisayarlar paneli veri katmani (G164-G / G181-B)
 *
 * Yerel ag (LAN) uzerinden ARP + DNS/mDNS/NetBIOS ad eslemesi ile agdaki makinelerden
 * makinelerini bulur (IP degisse de adla eslesir) ve :8600/metrics uzerinden
 * salt okuma yapar. Kimlik/parola gunluge yazilmaz; ekran kapaliyken
 * (/run/kk-pc-aktif taze degilken) yoklama tamamen durur.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define MAX_PC 16
#define MAX_ARP 64
#define MAX_AD_KALIP 6
#define RESP_MAX 65536
#define KESIF_TTL_SN 60

struct arp_girdi {
	char ip[32];
	char host[64];
	char dev[16];
};

struct pc_kayit {
	char ad[32];
	char hedef[192];	/* lan:kalip1,kalip2:8600/metrics veya http://host:port/path */
	char cozulmus_ip[32];
	int port;
	char path[64];
	int lan_mod;
	char kaliplar[MAX_AD_KALIP][32];
	int kalip_n;

	int online;
	int latency_ms;
	long ts;
	long last_seen_ts;
	char err[96];

	char host[64];
	char cpu_name[64];
	char gpu_name[64];
	char net_type[24];
	char disk_ozet[96];
	int has_cpu, has_cpu_temp, has_ram, has_gpu_temp, has_gpu_util;
	int has_bat, bat_charging;
	double cpu, cpu_temp, ram, gpu_temp, gpu_util, bat_pct, down_kbs, up_kbs;
	long ram_used_mb, ram_total_mb, gpu_mem_used_mb, gpu_mem_total_mb, uptime_s;
};

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static int my_atoi(const char *s)
{
	int neg = 0, v = 0;
	while (*s && isspace((unsigned char)*s)) s++;
	if (*s == '-') { neg = 1; s++; }
	else if (*s == '+') s++;
	while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
	return neg ? -v : v;
}

static int my_parse_double(const char *s, double *out)
{
	int neg = 0, any = 0;
	double v = 0.0, frac = 0.1;
	while (*s && isspace((unsigned char)*s)) s++;
	if (*s == '-') { neg = 1; s++; }
	else if (*s == '+') s++;
	while (*s >= '0' && *s <= '9') { v = v * 10.0 + (*s - '0'); s++; any = 1; }
	if (*s == '.') {
		s++;
		while (*s >= '0' && *s <= '9') { v += (*s - '0') * frac; frac *= 0.1; s++; any = 1; }
	}
	if (!any) return 0;
	*out = neg ? -v : v;
	return 1;
}

static int icase_sub(const char *hay, const char *ndl)
{
	size_t nl;
	if (!hay || !ndl || !*ndl) return 0;
	nl = strlen(ndl);
	for (; *hay; hay++) {
		size_t i = 0;
		while (i < nl && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)ndl[i]))
			i++;
		if (i == nl) return 1;
	}
	return 0;
}

static void hedef_ayris(struct pc_kayit *m)
{
	const char *p = m->hedef;
	m->lan_mod = 0;
	m->port = 8600;
	snprintf(m->path, sizeof(m->path), "/metrics");
	m->kalip_n = 0;

	if (strncmp(p, "lan:", 4) == 0) {
		char kopya[192], *sl, *col, *tok, *sp;
		m->lan_mod = 1;
		snprintf(kopya, sizeof(kopya), "%s", p + 4);
		sl = strchr(kopya, '/');
		if (sl) {
			snprintf(m->path, sizeof(m->path), "%s", sl);
			*sl = '\0';
		}
		col = strrchr(kopya, ':');
		if (col) {
			int prt = my_atoi(col + 1);
			if (prt > 0 && prt <= 65535) m->port = prt;
			*col = '\0';
		}
		sp = kopya;
		while ((tok = strsep(&sp, ",")) != NULL && m->kalip_n < MAX_AD_KALIP) {
			while (*tok && isspace((unsigned char)*tok)) tok++;
			char *e = tok + strlen(tok);
			while (e > tok && isspace((unsigned char)e[-1])) *--e = '\0';
			if (*tok)
				snprintf(m->kaliplar[m->kalip_n++], sizeof(m->kaliplar[0]), "%s", tok);
		}
		if (m->kalip_n == 0)
			snprintf(m->kaliplar[m->kalip_n++], sizeof(m->kaliplar[0]), "%s", m->ad);
		return;
	}

	/* Eski bicim: http://host:port/path */
	if (strncmp(p, "http://", 7) == 0) p += 7;
	const char *sl = strchr(p, '/');
	const char *hp_end = sl ? sl : p + strlen(p);
	const char *col = memchr(p, ':', (size_t)(hp_end - p));
	if (col) {
		size_t n = (size_t)(col - p);
		if (n > 0 && n < sizeof(m->cozulmus_ip)) {
			memcpy(m->cozulmus_ip, p, n);
			m->cozulmus_ip[n] = '\0';
		}
		int prt = my_atoi(col + 1);
		if (prt > 0 && prt <= 65535) m->port = prt;
	} else {
		size_t n = (size_t)(hp_end - p);
		if (n > 0 && n < sizeof(m->cozulmus_ip)) {
			memcpy(m->cozulmus_ip, p, n);
			m->cozulmus_ip[n] = '\0';
		}
		m->port = 80;
	}
	if (sl) snprintf(m->path, sizeof(m->path), "%s", sl);
}

static int conf_oku(const char *yol, struct pc_kayit *l, int maks)
{
	FILE *f = fopen(yol, "r");
	if (!f) return 0;
	char line[320];
	int n = 0;
	while (fgets(line, sizeof(line), f) && n < maks) {
		char *p = line;
		while (*p && isspace((unsigned char)*p)) p++;
		if (!*p || *p == '#') continue;
		char *eq = strchr(p, '=');
		if (!eq) continue;
		*eq = '\0';
		char *ad = p;
		char *u = eq + 1;
		char *e = ad + strlen(ad);
		while (e > ad && isspace((unsigned char)e[-1])) *--e = '\0';
		while (*u && isspace((unsigned char)*u)) u++;
		e = u + strlen(u);
		while (e > u && isspace((unsigned char)e[-1])) *--e = '\0';
		if (!*ad || !*u) continue;
		memset(&l[n], 0, sizeof(l[n]));
		snprintf(l[n].ad, sizeof(l[n].ad), "%s", ad);
		snprintf(l[n].hedef, sizeof(l[n].hedef), "%s", u);
		hedef_ayris(&l[n]);
		n++;
	}
	fclose(f);
	return n;
}

/* Yerel ag ARP + ters DNS + mDNS (.local) ile ad->IP kesfi */
static int arp_tablo_oku(const char *arp_yol, struct arp_girdi *out, int maks, int dns_coz)
{
	FILE *f = fopen(arp_yol, "r");
	if (!f) return 0;
	char line[256];
	int n = 0;
	if (fgets(line, sizeof(line), f)) { /* header */ }
	while (fgets(line, sizeof(line), f) && n < maks) {
		char *cols[6] = { 0 }, *p = line;
		int ci = 0;
		while (*p && ci < 6) {
			while (*p && isspace((unsigned char)*p)) p++;
			if (!*p) break;
			cols[ci++] = p;
			while (*p && !isspace((unsigned char)*p)) p++;
			if (*p) *p++ = '\0';
		}
		if (ci < 6) continue;
		const char *ip = cols[0], *fl = cols[2], *mac = cols[3], *dev = cols[5];
		if ((strncmp(mac, "00:00:00", 8) == 0 && strcmp(mac + 8, ":00:00:00") == 0) || strcmp(fl, "0x0") == 0)
			continue;
		if (strcmp(dev, "wlan0") != 0 && strcmp(dev, "usb0") != 0 && strncmp(dev, "eth", 3) != 0 && strncmp(dev, "enx", 3) != 0)
			continue;
		memset(&out[n], 0, sizeof(out[n]));
		snprintf(out[n].ip, sizeof(out[n].ip), "%.31s", ip);
		snprintf(out[n].dev, sizeof(out[n].dev), "%.15s", dev);
		if (strcmp(ip, "172.16.42.2") == 0) {
			snprintf(out[n].host, sizeof(out[n].host), "USB-Host");
		} else if (dns_coz) {
			struct sockaddr_in sa;
			memset(&sa, 0, sizeof(sa));
			sa.sin_family = AF_INET;
			if (inet_pton(AF_INET, ip, &sa.sin_addr) == 1) {
				if (getnameinfo((struct sockaddr *)&sa, sizeof(sa),
						out[n].host, sizeof(out[n].host),
						NULL, 0, NI_NAMEREQD) != 0)
					out[n].host[0] = '\0';
			}
		}
		n++;
	}
	fclose(f);
	return n;
}

static int netbios_ad_sorgu(const char *ip, char *out, size_t olen)
{
	/* RFC 1002 NBSTAT (Node Status) tek UDP paket: Windows/Samba makinelerin NetBIOS adini cozer */
	static const unsigned char req[50] = {
		0x4b, 0x4b, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x20, 0x43, 0x4b, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
		0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
		0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x00, 0x00, 0x21,
		0x00, 0x01
	};
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) return -1;
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(137);
	if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) { close(fd); return -1; }
	(void)sendto(fd, req, sizeof(req), 0, (struct sockaddr *)&sa, sizeof(sa));
	struct pollfd pf = { .fd = fd, .events = POLLIN };
	if (poll(&pf, 1, 150) > 0) {
		unsigned char buf[256];
		ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n >= 57 + 18) {
			int num = buf[56];
			if (num > 0) {
				char nb[16];
				memcpy(nb, buf + 57, 15);
				nb[15] = '\0';
				for (int i = 14; i >= 0 && nb[i] == ' '; i--) nb[i] = '\0';
				if (nb[0]) {
					snprintf(out, olen, "%s", nb);
					close(fd);
					return 0;
				}
			}
		}
	}
	close(fd);
	return -1;
}

static int mdns_veya_dns_coz(const char *ad, char *ip_out, size_t iplen)
{
	struct in_addr ia;
	if (inet_pton(AF_INET, ad, &ia) == 1) {
		snprintf(ip_out, iplen, "%s", ad);
		return 0;
	}
	char aday[2][80];
	snprintf(aday[0], sizeof(aday[0]), "%s.local", ad);
	snprintf(aday[1], sizeof(aday[1]), "%s", ad);
	for (int k = 0; k < 2; k++) {
		struct addrinfo hints, *res = NULL;
		memset(&hints, 0, sizeof(hints));
		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_STREAM;
		if (getaddrinfo(aday[k], NULL, &hints, &res) == 0 && res) {
			struct sockaddr_in *sin = (struct sockaddr_in *)res->ai_addr;
			if (inet_ntop(AF_INET, &sin->sin_addr, ip_out, (socklen_t)iplen)) {
				freeaddrinfo(res);
				return 0;
			}
			freeaddrinfo(res);
		}
	}
	return -1;
}

static int lan_hedef_coz(struct pc_kayit *m, const struct arp_girdi *arp, int arp_n, int dns_izin)
{
	if (!m->lan_mod)
		return m->cozulmus_ip[0] ? 0 : -1;

	/* 1) Once ARP + ters-DNS/NetBIOS tablosunda ad kalibi esle */
	for (int k = 0; k < m->kalip_n; k++) {
		const char *pat = m->kaliplar[k];
		struct in_addr ia;
		if (inet_pton(AF_INET, pat, &ia) == 1) {
			/* Dogrudan IP yedegi (orn. 172.16.42.2 USB) yalniz ARP'ta canliysa veya son care */
			for (int i = 0; i < arp_n; i++) {
				if (strcmp(arp[i].ip, pat) == 0) {
					snprintf(m->cozulmus_ip, sizeof(m->cozulmus_ip), "%s", arp[i].ip);
					return 0;
				}
			}
			continue;
		}
		for (int i = 0; i < arp_n; i++) {
			if (arp[i].host[0] && icase_sub(arp[i].host, pat)) {
				snprintf(m->cozulmus_ip, sizeof(m->cozulmus_ip), "%s", arp[i].ip);
				return 0;
			}
		}
	}

	/* 2) mDNS (.local) / sistem DNS cozumu */
	if (dns_izin) {
		for (int k = 0; k < m->kalip_n; k++) {
			struct in_addr ia;
			if (inet_pton(AF_INET, m->kaliplar[k], &ia) == 1)
				continue;
			if (mdns_veya_dns_coz(m->kaliplar[k], m->cozulmus_ip, sizeof(m->cozulmus_ip)) == 0)
				return 0;
		}
	}

	/* 3) Kalip listesinde sabit yerel yedek IP varsa (orn. 172.16.42.2) onu kullan */
	for (int k = 0; k < m->kalip_n; k++) {
		struct in_addr ia;
		if (inet_pton(AF_INET, m->kaliplar[k], &ia) == 1) {
			snprintf(m->cozulmus_ip, sizeof(m->cozulmus_ip), "%s", m->kaliplar[k]);
			return 0;
		}
	}
	return -1;
}

static int http_get_ip(const char *ip, int port, const char *path, int timeout_ms,
		       char *body, size_t bmax, char *err, size_t emax)
{
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) {
		struct hostent *he = gethostbyname(ip);
		if (!he || !he->h_addr_list[0]) {
			snprintf(err, emax, "ad cozulemedi");
			return -1;
		}
		memcpy(&sa.sin_addr, he->h_addr_list[0], 4);
	}
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		snprintf(err, emax, "socket hatasi");
		return -1;
	}
	long long deadline = now_ms() + timeout_ms;
	int r = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
	if (r < 0 && errno != EINPROGRESS) {
		snprintf(err, emax, "baglanti reddedildi");
		close(fd);
		return -1;
	}
	if (r < 0) {
		struct pollfd pf = { .fd = fd, .events = POLLOUT };
		int rem = (int)(deadline - now_ms());
		if (rem < 1) rem = 1;
		int pr = poll(&pf, 1, rem);
		if (pr <= 0) {
			snprintf(err, emax, pr == 0 ? "zaman asimi" : "poll hatasi");
			close(fd);
			return -1;
		}
		int soerr = 0; socklen_t sl = sizeof(soerr);
		getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl);
		if (soerr != 0) {
			snprintf(err, emax, soerr == ECONNREFUSED ? "port 8600 kapali" : "ulasilamiyor");
			close(fd);
			return -1;
		}
	}
	char req[256];
	int rn = snprintf(req, sizeof(req),
		"GET %s HTTP/1.0\r\nHost: localhost:%d\r\nUser-Agent: kk-pc-izle/2\r\nConnection: close\r\n\r\n",
		path, port);
	if (send(fd, req, (size_t)rn, MSG_NOSIGNAL) != rn) {
		snprintf(err, emax, "gonderim hatasi");
		close(fd);
		return -1;
	}
	char *raw = malloc(RESP_MAX);
	if (!raw) { close(fd); snprintf(err, emax, "oom"); return -1; }
	size_t tot = 0;
	while (tot + 1 < RESP_MAX) {
		long long rem = deadline - now_ms();
		if (rem <= 0) { free(raw); close(fd); snprintf(err, emax, "okuma zaman asimi"); return -1; }
		struct pollfd pf = { .fd = fd, .events = POLLIN };
		int pr = poll(&pf, 1, (int)rem);
		if (pr <= 0) { free(raw); close(fd); snprintf(err, emax, "okuma zaman asimi"); return -1; }
		ssize_t n = recv(fd, raw + tot, RESP_MAX - 1 - tot, 0);
		if (n <= 0) break;
		tot += (size_t)n;
	}
	close(fd);
	raw[tot] = '\0';
	char *sep = strstr(raw, "\r\n\r\n");
	if (!sep || !strstr(raw, " 200 ")) {
		free(raw);
		snprintf(err, emax, "gecersiz http");
		return -1;
	}
	sep += 4;
	size_t blen = strlen(sep);
	if (blen >= bmax) blen = bmax - 1;
	memcpy(body, sep, blen);
	body[blen] = '\0';
	free(raw);
	return 0;
}

static const char *json_bul(const char *j, const char *key)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	const char *p = strstr(j, pat);
	if (!p) return NULL;
	p += strlen(pat);
	while (*p && (isspace((unsigned char)*p) || *p == ':')) p++;
	return p;
}

static int json_str(const char *j, const char *key, char *out, size_t omax)
{
	const char *p = json_bul(j, key);
	if (!p || *p != '"') return 0;
	p++;
	size_t i = 0;
	while (*p && *p != '"' && i + 1 < omax) {
		if (*p == '\\' && p[1]) p++;
		out[i++] = *p++;
	}
	out[i] = '\0';
	return 1;
}

static int json_num(const char *j, const char *key, double *val)
{
	const char *p = json_bul(j, key);
	if (!p || strncmp(p, "null", 4) == 0) return 0;
	return my_parse_double(p, val);
}

static int json_bool(const char *j, const char *key, int *val)
{
	const char *p = json_bul(j, key);
	if (!p) return 0;
	if (strncmp(p, "true", 4) == 0) { *val = 1; return 1; }
	if (strncmp(p, "false", 5) == 0) { *val = 0; return 1; }
	return 0;
}

static void json_escape(FILE *f, const char *s)
{
	fputc('"', f);
	for (; s && *s; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') { fputc('\\', f); fputc(c, f); }
		else if (c < 0x20) fputc(' ', f);
		else fputc(c, f);
	}
	fputc('"', f);
}

static void metrik_coz(struct pc_kayit *pc, const char *body)
{
	double v = 0;
	int b = 0;
	pc->host[0] = pc->cpu_name[0] = pc->gpu_name[0] = pc->net_type[0] = pc->disk_ozet[0] = '\0';
	json_str(body, "host", pc->host, sizeof(pc->host));
	json_str(body, "cpu_name", pc->cpu_name, sizeof(pc->cpu_name));
	json_str(body, "gpu_name", pc->gpu_name, sizeof(pc->gpu_name));
	json_str(body, "active_type", pc->net_type, sizeof(pc->net_type));
	pc->has_cpu = json_num(body, "cpu", &pc->cpu);
	pc->has_cpu_temp = json_num(body, "cpu_temp", &pc->cpu_temp);
	pc->has_ram = json_num(body, "ram", &pc->ram);
	if (json_num(body, "ram_used_mb", &v)) pc->ram_used_mb = (long)v;
	if (json_num(body, "ram_total_mb", &v)) pc->ram_total_mb = (long)v;
	pc->has_gpu_temp = json_num(body, "gpu", &pc->gpu_temp);
	pc->has_gpu_util = json_num(body, "gpu_util", &pc->gpu_util);
	if (json_num(body, "gpu_mem_used_mb", &v)) pc->gpu_mem_used_mb = (long)v;
	if (json_num(body, "gpu_mem_total_mb", &v)) pc->gpu_mem_total_mb = (long)v;
	/* Pil varsa (battery_pct veya battery) */
	pc->has_bat = json_num(body, "battery_pct", &pc->bat_pct);
	if (!pc->has_bat) pc->has_bat = json_num(body, "battery", &pc->bat_pct);
	pc->bat_charging = (json_bool(body, "battery_charging", &b) && b) ? 1 : 0;
	if (json_num(body, "down_kbs", &v)) pc->down_kbs = v;
	if (json_num(body, "up_kbs", &v)) pc->up_kbs = v;
	if (json_num(body, "uptime", &v)) pc->uptime_s = (long)v;
	/* Ilk disk ozeti (varsa) */
	const char *dp = strstr(body, "\"disks\"");
	if (dp) {
		char mnt[32] = "";
		double pct = 0, free_gb = 0;
		if (json_str(dp, "mount", mnt, sizeof(mnt)) && json_num(dp, "pct", &pct)) {
			if (json_num(dp, "free_gb", &free_gb))
				snprintf(pc->disk_ozet, sizeof(pc->disk_ozet), "%s %.0f%% (%.0f GB bos)", mnt, pct, free_gb);
			else
				snprintf(pc->disk_ozet, sizeof(pc->disk_ozet), "%s %.0f%%", mnt, pct);
		}
	}
}

static void tek_oku(struct pc_kayit *pc, int timeout_ms)
{
	long long t0 = now_ms();
	char *body = malloc(RESP_MAX);
	pc->ts = (long)time(NULL);
	pc->online = 0;
	pc->err[0] = '\0';
	if (!body) { snprintf(pc->err, sizeof(pc->err), "oom"); return; }
	if (!pc->cozulmus_ip[0]) {
		snprintf(pc->err, sizeof(pc->err), "agda bulunamadi");
		pc->latency_ms = 0;
		free(body);
		return;
	}
	if (http_get_ip(pc->cozulmus_ip, pc->port, pc->path, timeout_ms, body, RESP_MAX, pc->err, sizeof(pc->err)) == 0) {
		pc->online = 1;
		pc->last_seen_ts = pc->ts;
		metrik_coz(pc, body);
	}
	pc->latency_ms = (int)(now_ms() - t0);
	free(body);
}

static void json_yaz(FILE *f, const struct pc_kayit *l, int n)
{
	fprintf(f, "{\n  \"ts\": %ld,\n  \"machines\": [\n", (long)time(NULL));
	for (int i = 0; i < n; i++) {
		const struct pc_kayit *m = &l[i];
		fprintf(f, "    {\"name\": "); json_escape(f, m->ad);
		fprintf(f, ", \"online\": %s, \"latency_ms\": %d, \"ts\": %ld, \"last_seen_ts\": %ld",
			m->online ? "true" : "false", m->latency_ms, m->ts, m->last_seen_ts);
		if (!m->online) {
			fprintf(f, ", \"error\": "); json_escape(f, m->err);
		} else {
			fprintf(f, ", \"host\": "); json_escape(f, m->host);
			fprintf(f, ", \"cpu_name\": "); json_escape(f, m->cpu_name);
			fprintf(f, ", \"cpu\": %.1f, \"cpu_temp\": %.1f, \"ram\": %.1f",
				m->has_cpu ? m->cpu : -1.0, m->has_cpu_temp ? m->cpu_temp : -1.0,
				m->has_ram ? m->ram : -1.0);
			fprintf(f, ", \"ram_used_mb\": %ld, \"ram_total_mb\": %ld",
				m->ram_used_mb, m->ram_total_mb);
			fprintf(f, ", \"gpu_name\": "); json_escape(f, m->gpu_name);
			if (m->has_gpu_temp) fprintf(f, ", \"gpu_temp\": %.1f", m->gpu_temp);
			else fprintf(f, ", \"gpu_temp\": null");
			if (m->has_gpu_util) fprintf(f, ", \"gpu_util\": %.1f", m->gpu_util);
			else fprintf(f, ", \"gpu_util\": null");
			fprintf(f, ", \"gpu_mem_used_mb\": %ld, \"gpu_mem_total_mb\": %ld",
				m->gpu_mem_used_mb, m->gpu_mem_total_mb);
			if (m->has_bat)
				fprintf(f, ", \"battery_pct\": %.0f, \"battery_charging\": %s",
					m->bat_pct, m->bat_charging ? "true" : "false");
			else
				fprintf(f, ", \"battery_pct\": null");
			fprintf(f, ", \"disk\": "); json_escape(f, m->disk_ozet);
			fprintf(f, ", \"net_type\": "); json_escape(f, m->net_type);
			fprintf(f, ", \"net_down_kbs\": %.1f, \"net_up_kbs\": %.1f, \"uptime_s\": %ld",
				m->down_kbs, m->up_kbs, m->uptime_s);
		}
		fprintf(f, "}%s\n", (i + 1 < n) ? "," : "");
	}
	fprintf(f, "  ]\n}\n");
}

static void onbellek_yaz(const char *yol, const struct pc_kayit *l, int n)
{
	char tmp[256];
	snprintf(tmp, sizeof(tmp), "%s.tmp", yol);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	json_yaz(f, l, n);
	fclose(f);
	rename(tmp, yol);
	chmod(yol, 0644);
}

static void son_gorulme_yukle(const char *yol, struct pc_kayit *l, int n)
{
	FILE *f = fopen(yol, "r");
	if (!f) return;
	char line[128];
	while (fgets(line, sizeof(line), f)) {
		char *p = line, *ad, *ts_s;
		long ts = 0;
		while (*p && isspace((unsigned char)*p)) p++;
		if (!*p) continue;
		ad = p;
		while (*p && !isspace((unsigned char)*p)) p++;
		if (!*p) continue;
		*p++ = '\0';
		while (*p && isspace((unsigned char)*p)) p++;
		ts_s = p;
		while (*ts_s >= '0' && *ts_s <= '9') { ts = ts * 10L + (*ts_s - '0'); ts_s++; }
		if (ts > 0) {
			for (int i = 0; i < n; i++) {
				if (strcmp(l[i].ad, ad) == 0 && ts > l[i].last_seen_ts)
					l[i].last_seen_ts = ts;
			}
		}
	}
	fclose(f);
}

static void son_gorulme_kaydet(const char *yol, const struct pc_kayit *l, int n)
{
	char tmp[256];
	snprintf(tmp, sizeof(tmp), "%s.tmp", yol);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	for (int i = 0; i < n; i++) {
		if (l[i].last_seen_ts > 0)
			fprintf(f, "%s %ld\n", l[i].ad, l[i].last_seen_ts);
	}
	fclose(f);
	rename(tmp, yol);
}

static void metin_bas(const struct pc_kayit *l, int n)
{
	printf("kk-pc-izle ts=%ld makine=%d\n", (long)time(NULL), n);
	for (int i = 0; i < n; i++) {
		const struct pc_kayit *m = &l[i];
		if (!m->online) {
			printf("  %-8s  CEVRIMDISI  (%d ms)  %s\n", m->ad, m->latency_ms, m->err);
			continue;
		}
		char gpu[96] = "-", bat[32] = "-";
		if (m->gpu_name[0])
			snprintf(gpu, sizeof(gpu), "%s %.0f%% %.0fC",
				m->gpu_name, m->has_gpu_util ? m->gpu_util : 0.0,
				m->has_gpu_temp ? m->gpu_temp : 0.0);
		if (m->has_bat)
			snprintf(bat, sizeof(bat), "%.0f%%%s", m->bat_pct, m->bat_charging ? "+" : "");
		printf("  %-8s  ACIK  CPU %.1f%% (%.0fC)  RAM %.1f%%  GPU %s  PIL %s  [%d ms]\n",
			m->ad, m->cpu, m->cpu_temp, m->ram, gpu, bat, m->latency_ms);
	}
}

static int aktif_mi(const char *yol)
{
	struct stat st;
	if (stat(yol, &st) != 0) return 0;
	return (time(NULL) - st.st_mtime) <= 15;
}

static int kesif_tazele(struct pc_kayit *l, int n)
{
	struct arp_girdi arp[MAX_ARP];
	int arp_n = arp_tablo_oku("/proc/net/arp", arp, MAX_ARP, 1);
	for (int i = 0; i < arp_n; i++) {
		if (!arp[i].host[0] && strcmp(arp[i].dev, "wlan0") == 0)
			(void)netbios_ad_sorgu(arp[i].ip, arp[i].host, sizeof(arp[i].host));
	}
	int coz = 0;
	for (int i = 0; i < n; i++) {
		if (lan_hedef_coz(&l[i], arp, arp_n, 1) == 0)
			coz++;
	}
	return coz;
}

static int birim_dene(void)
{
	int p = 0, f = 0;
#define CHK(c, m) do { if (c) p++; else { f++; fprintf(stderr, "FAIL: %s\n", m); } } while (0)
	struct pc_kayit m;
	memset(&m, 0, sizeof(m));
	snprintf(m.ad, sizeof(m.ad), "Makine-A");
	snprintf(m.hedef, sizeof(m.hedef), "lan:Makine-A,host-a:8600/metrics");
	hedef_ayris(&m);
	CHK(m.lan_mod == 1 && m.port == 8600 && strcmp(m.path, "/metrics") == 0 && m.kalip_n == 2, "lan hedef ayris");

	struct arp_girdi arp[2] = {
		{ "192.0.2.10", "Makine-A-LAPTOP", "wlan0" },
		{ "172.16.42.2", "USB-Host", "usb0" }
	};
	CHK(lan_hedef_coz(&m, arp, 2, 0) == 0 && strcmp(m.cozulmus_ip, "192.0.2.10") == 0, "ARP ad esleme (IP degisse de adla)");

	/* IP degisince yeni IP'yi bulur */
	snprintf(arp[0].ip, sizeof(arp[0].ip), "192.0.2.99");
	m.cozulmus_ip[0] = '\0';
	CHK(lan_hedef_coz(&m, arp, 2, 0) == 0 && strcmp(m.cozulmus_ip, "192.0.2.99") == 0, "IP degisimi sonrasi yeniden esleme");

	/* JSON metrik + pil + disk cozumu */
	const char *j = "{\"host\":\"demo-pc\",\"cpu\":22.5,\"cpu_temp\":61.0,\"ram\":48.2,"
		"\"ram_used_mb\":7800,\"ram_total_mb\":16384,\"gpu\":45.0,\"gpu_util\":12.0,"
		"\"gpu_name\":\"RTX 3060\",\"gpu_mem_used_mb\":1024,\"gpu_mem_total_mb\":6144,"
		"\"cpu_name\":\"Core i7\",\"battery_pct\":84,\"battery_charging\":true,"
		"\"disks\":[{\"mount\":\"/\",\"pct\":42.0,\"free_gb\":120.5}],\"down_kbs\":12.5,\"up_kbs\":3.2,\"uptime\":3600}";
	metrik_coz(&m, j);
	CHK(m.has_cpu && m.cpu > 22.0 && m.has_cpu_temp && m.cpu_temp > 60.0, "CPU + sicaklik");
	CHK(m.has_ram && m.ram_used_mb == 7800 && m.ram_total_mb == 16384, "RAM");
	CHK(m.has_gpu_temp && m.has_gpu_util && strcmp(m.gpu_name, "RTX 3060") == 0, "GPU");
	CHK(m.has_bat && m.bat_pct == 84.0 && m.bat_charging == 1, "Pil + sarj durumu");
	CHK(strstr(m.disk_ozet, "42%") != NULL && strstr(m.disk_ozet, "120 GB") != NULL, "Disk ozeti");

	/* Pil yoksa has_bat=0 */
	metrik_coz(&m, "{\"host\":\"masa\",\"cpu\":5.0,\"ram\":20.0}");
	CHK(m.has_bat == 0 && m.has_gpu_temp == 0, "Pil/GPU yoksa 0");

	printf("kk-pc-izle --dene: PASS=%d FAIL=%d\n", p, f);
	return f ? 1 : 0;
#undef CHK
}

int main(int argc, char **argv)
{
	const char *conf = "/etc/kk-pc.conf";
	const char *cache = "/run/kk-pc-izle.json";
	const char *aktif = "/run/kk-pc-aktif";
	const char *son_yol = "/run/kk-pc-son-gorulme";
	int timeout_ms = 1500;
	int as_json = 0, oku = 0, izle = 0;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--dene")) return birim_dene();
		else if (!strcmp(argv[i], "--conf") && i + 1 < argc) conf = argv[++i];
		else if (!strcmp(argv[i], "--onbellek") && i + 1 < argc) cache = argv[++i];
		else if (!strcmp(argv[i], "--aktif-dosya") && i + 1 < argc) aktif = argv[++i];
		else if (!strcmp(argv[i], "--timeout") && i + 1 < argc) { double tv = 1.5; my_parse_double(argv[++i], &tv); timeout_ms = (int)(tv * 1000.0); }
		else if (!strcmp(argv[i], "--json")) as_json = 1;
		else if (!strcmp(argv[i], "--oku")) oku = 1;
		else if (!strcmp(argv[i], "--izle") && i + 1 < argc) izle = my_atoi(argv[++i]);
	}

	if (oku) {
		FILE *f = fopen(cache, "r");
		if (!f) { fprintf(stderr, "onbellek yok: %s\n", cache); return 1; }
		char buf[4096]; size_t r;
		while ((r = fread(buf, 1, sizeof(buf), f)) > 0) fwrite(buf, 1, r, stdout);
		fclose(f);
		return 0;
	}

	struct pc_kayit l[MAX_PC];
	int n = conf_oku(conf, l, MAX_PC);
	son_gorulme_yukle(son_yol, l, n);

	if (izle > 0) {
		long son_kesif = 0;
		if (izle < 3) izle = 3;
		for (;;) {
			if (aktif_mi(aktif)) {
				long simdi = (long)time(NULL);
				int eksik = 0;
				if (n == 0) {
					n = conf_oku(conf, l, MAX_PC);
					son_gorulme_yukle(son_yol, l, n);
				}
				for (int i = 0; i < n; i++)
					if (!l[i].cozulmus_ip[0] || !l[i].online) eksik = 1;
				if (simdi - son_kesif >= KESIF_TTL_SN || (eksik && simdi - son_kesif >= 15)) {
					kesif_tazele(l, n);
					son_kesif = simdi;
				}
				for (int i = 0; i < n; i++)
					tek_oku(&l[i], timeout_ms);
				son_gorulme_kaydet(son_yol, l, n);
				onbellek_yaz(cache, l, n);
			}
			sleep((unsigned int)izle);
		}
	}

	kesif_tazele(l, n);
	for (int i = 0; i < n; i++)
		tek_oku(&l[i], timeout_ms);
	son_gorulme_kaydet(son_yol, l, n);
	onbellek_yaz(cache, l, n);
	if (as_json) json_yaz(stdout, l, n);
	else metin_bas(l, n);
	return 0;
}
