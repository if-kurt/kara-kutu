/*
 * Kara Kutu G165-D: Flipper Arac Seti arka uc ikilisi (/usr/local/sbin/kk-arac)
 * Kapsam: yalniz kullanicinin kendi cihazlari, kendi makineleri ve kendi agi.
 * Guvenlik kurallari:
 *  - D1: DuckyScript alt kumesi; /run/kk-hid/gonderim-acik=1 olmadan calismaz; SysRq YASAK.
 *  - D2: Yalniz pasif/gosterim Wi-Fi kesif (deauth/enjeksiyon/monitor YOK; BSSID/MAC YOK).
 *  - D3: Yalniz BLE ad + RSSI gosterim (MAC adresi ASLA basilmaz).
 *  - D4: Port kontrolu YALNIZ beyaz listedeki kendi makineler (/etc/kk-pc-lan.conf, /etc/kk-pc.conf);
 *        paket yakalama YALNIZ cihazin kendi wlan0/usb0 arayuzunde (MAC/payload yok).
 *  - D5: USB depolama YALNIZ salt okunur (MS_RDONLY|MS_NOEXEC|MS_NOSUID|MS_NODEV) + aninda umount;
 *        USB-seri YALNIZ /dev/ttyUSB* veya /dev/ttyACM* 115200 8N1.
 *  - D6: Mevcut /usr/local/sbin/kk-usb-kip uzerinden gadget secimi (Ana Makine korumasi aynen).
 *  - D7: NFC salt okuma donanim durumu (yeni yazma yok).
 */
#define _DEFAULT_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define HID_DIR_DEFAULT "/etc/kk-hid"
#define HID_ANAHTAR_DEFAULT "/run/kk-hid/gonderim-acik"
#define PC_CONF_DEFAULT "/etc/kk-pc.conf"
#define UIBC_TUS_SOCK "/run/kk-mice/uibc-tus"
#define USB_RO_MNT "/mnt/kk-usb-ro"

static const char *env_or(const char *k, const char *def)
{
	const char *v = getenv(k);
	return (v && *v) ? v : def;
}

static long mono_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long)(ts.tv_sec * 1000L + ts.tv_nsec / 1000000L);
}

static int guvenli_dosya_ad(const char *ad)
{
	size_t n = ad ? strlen(ad) : 0;
	if (n < 5 || n > 64) return 0;
	if (strcmp(ad + n - 4, ".txt") != 0) return 0;
	if (strstr(ad, "..") != NULL) return 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)ad[i];
		if (!(isalnum(c) || c == '.' || c == '_' || c == '-'))
			return 0;
	}
	return 1;
}

static int mac_benzeri_mi(const char *s)
{
	if (!s) return 1;
	size_t n = strlen(s);
	if (n == 17) {
		int sep = 0, hex = 0;
		for (size_t i = 0; i < 17; i++) {
			if (i % 3 == 2) {
				if (s[i] == ':' || s[i] == '-') sep++;
			} else if (isxdigit((unsigned char)s[i])) {
				hex++;
			}
		}
		if (sep == 5 && hex == 12) return 1;
	}
	return 0;
}

static void ornek_betikleri_kur(const char *dir)
{
	DIR *d = opendir(dir);
	int say = 0;
	if (!d) {
		mkdir(dir, 0755);
	} else {
		struct dirent *de;
		while ((de = readdir(d)) != NULL) {
			if (guvenli_dosya_ad(de->d_name)) say++;
		}
		closedir(d);
	}
	if (say > 0) return;

	static const struct { const char *ad; const char *icerik; } orn[3] = {
		{ "01-not-defteri.txt",
		  "REM Ornek: Windows Not Defteri ac ve metin yaz\n"
		  "GUI r\n"
		  "DELAY 500\n"
		  "STRING notepad\n"
		  "ENTER\n"
		  "DELAY 700\n"
		  "STRING Merhaba Kara Kutu!\n" },
		{ "02-sistem-bilgi.txt",
		  "REM Ornek: Windows Sistem Bilgisi penceresini ac\n"
		  "GUI r\n"
		  "DELAY 400\n"
		  "STRING msinfo32\n"
		  "ENTER\n" },
		{ "03-ekran-alintisi.txt",
		  "REM Ornek: Ekran alintisi aracini ac (Win+Shift+S)\n"
		  "GUI-SHIFT s\n" }
	};
	for (int i = 0; i < 3; i++) {
		char yol[256];
		snprintf(yol, sizeof(yol), "%s/%s", dir, orn[i].ad);
		FILE *f = fopen(yol, "w");
		if (f) {
			fputs(orn[i].icerik, f);
			fclose(f);
		}
	}
}

/* --- D1: USB HID / BadUSB betik calistirici --- */
static int hid_liste(void)
{
	const char *dir = env_or("KK_HID_DIR", HID_DIR_DEFAULT);
	ornek_betikleri_kur(dir);
	DIR *d = opendir(dir);
	if (!d) return 1;

	char adlar[32][68];
	int n = 0;
	struct dirent *de;
	while ((de = readdir(d)) != NULL && n < 32) {
		if (!guvenli_dosya_ad(de->d_name)) continue;
		snprintf(adlar[n++], sizeof(adlar[0]), "%.64s", de->d_name);
	}
	closedir(d);

	for (int i = 0; i < n; i++)
		for (int j = i + 1; j < n; j++)
			if (strcmp(adlar[i], adlar[j]) > 0) {
				char t[68];
				memcpy(t, adlar[i], sizeof(t));
				memcpy(adlar[i], adlar[j], sizeof(t));
				memcpy(adlar[j], t, sizeof(t));
			}

	for (int i = 0; i < n; i++) {
		char yol[256], ilk[128] = "";
		snprintf(yol, sizeof(yol), "%.180s/%.64s", dir, adlar[i]);
		FILE *f = fopen(yol, "r");
		if (f) {
			if (fgets(ilk, sizeof(ilk), f)) {
				ilk[strcspn(ilk, "\r\n")] = 0;
				if (strncmp(ilk, "REM ", 4) == 0)
					memmove(ilk, ilk + 4, strlen(ilk + 4) + 1);
			}
			fclose(f);
		}
		for (char *p = ilk; *p; p++) if (*p == '|') *p = ' ';
		printf("HID|%s|%s\n", adlar[i], ilk[0] ? ilk : "Betik");
	}
	return 0;
}

static int hid_oku(const char *ad)
{
	if (!guvenli_dosya_ad(ad)) {
		fprintf(stderr, "gecersiz dosya adi\n");
		return 2;
	}
	char yol[256], satir[256];
	snprintf(yol, sizeof(yol), "%s/%s", env_or("KK_HID_DIR", HID_DIR_DEFAULT), ad);
	FILE *f = fopen(yol, "r");
	if (!f) return 1;
	int say = 0;
	while (fgets(satir, sizeof(satir), f) && say < 40) {
		fputs(satir, stdout);
		say++;
	}
	fclose(f);
	return 0;
}

static int hid_anahtar_acik(void)
{
	FILE *f = fopen(env_or("KK_HID_ANAHTAR", HID_ANAHTAR_DEFAULT), "r");
	if (!f) return 0;
	char b[16] = "";
	if (!fgets(b, sizeof(b), f)) { fclose(f); return 0; }
	fclose(f);
	return b[0] == '1';
}

static int calistir_komut(const char *const argv[])
{
	pid_t pid = fork();
	if (pid < 0) return -1;
	if (pid == 0) {
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) {
			dup2(dn, 0);
			dup2(dn, 1);
			dup2(dn, 2);
			if (dn > 2) close(dn);
		}
		execv(argv[0], (char *const *)argv);
		_exit(127);
	}
	int st = 0;
	if (waitpid(pid, &st, 0) < 0) return -1;
	return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

static int uibc_gonder(const char *komut)
{
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) return -1;
	struct sockaddr_un sa;
	memset(&sa, 0, sizeof(sa));
	sa.sun_family = AF_UNIX;
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", env_or("KK_UIBC_TUS", UIBC_TUS_SOCK));
	struct timeval tv = { 1, 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		close(fd);
		return -1;
	}
	char buf[384];
	int n = snprintf(buf, sizeof(buf), "%s\n", komut);
	ssize_t w = (n > 0) ? write(fd, buf, (size_t)n) : -1;
	close(fd);
	return (w == n) ? 0 : -1;
}

static int ducky_satir_guvenli(const char *satir)
{
	char tmp[256];
	snprintf(tmp, sizeof(tmp), "%s", satir);
	for (char *p = tmp; *p; p++) *p = (char)tolower((unsigned char)*p);
	if (strstr(tmp, "sysrq") || strstr(tmp, "printscreen") || strstr(tmp, "prtsc"))
		return 0;
	return 1;
}

static int ducky_satir_uygula(const char *satir_in, int uibc, int kuru, int *top_ms)
{
	char s[256];
	snprintf(s, sizeof(s), "%s", satir_in);
	s[strcspn(s, "\r\n")] = 0;
	char *p = s;
	while (*p == ' ' || *p == '\t') p++;
	if (!*p || strncmp(p, "REM", 3) == 0 || *p == '#') return 0;
	if (!ducky_satir_guvenli(p)) return -2;

	if (strncmp(p, "DELAY ", 6) == 0) {
		long ms = strtol(p + 6, NULL, 10);
		if (ms < 0) ms = 0;
		if (ms > 5000) ms = 5000;
		if (*top_ms + (int)ms > 20000) return -3;
		*top_ms += (int)ms;
		if (!kuru && ms > 0) usleep((useconds_t)ms * 1000u);
		return 0;
	}

	if (strncmp(p, "STRING ", 7) == 0) {
		const char *metin = p + 7;
		if (kuru) return 0;
		if (uibc) {
			char cmd[320];
			snprintf(cmd, sizeof(cmd), "yaz %s", metin);
			return uibc_gonder(cmd);
		}
		const char *av[] = { "/usr/local/bin/kk-hid", "yaz", metin, NULL };
		return calistir_komut(av);
	}

	/* Tek tus veya kisayol -> kk-hid tus / uibc tus */
	char ifade[96] = "";
	if (strcmp(p, "ENTER") == 0) snprintf(ifade, sizeof(ifade), "enter");
	else if (strcmp(p, "TAB") == 0) snprintf(ifade, sizeof(ifade), "tab");
	else if (strcmp(p, "ESC") == 0 || strcmp(p, "ESCAPE") == 0) snprintf(ifade, sizeof(ifade), "esc");
	else if (strcmp(p, "SPACE") == 0) snprintf(ifade, sizeof(ifade), "space");
	else if (strcmp(p, "BACKSPACE") == 0) snprintf(ifade, sizeof(ifade), "backspace");
	else if (strcmp(p, "UP") == 0) snprintf(ifade, sizeof(ifade), "up");
	else if (strcmp(p, "DOWN") == 0) snprintf(ifade, sizeof(ifade), "down");
	else if (strcmp(p, "LEFT") == 0) snprintf(ifade, sizeof(ifade), "left");
	else if (strcmp(p, "RIGHT") == 0) snprintf(ifade, sizeof(ifade), "right");
	else if (strncmp(p, "GUI-SHIFT ", 10) == 0) snprintf(ifade, sizeof(ifade), "win+shift+%s", p + 10);
	else if (strncmp(p, "CTRL-SHIFT ", 11) == 0) snprintf(ifade, sizeof(ifade), "ctrl+shift+%s", p + 11);
	else if (strncmp(p, "CTRL-ALT ", 9) == 0) snprintf(ifade, sizeof(ifade), "ctrl+alt+%s", p + 9);
	else if (strncmp(p, "GUI ", 4) == 0) snprintf(ifade, sizeof(ifade), "win+%s", p + 4);
	else if (strcmp(p, "GUI") == 0 || strcmp(p, "WINDOWS") == 0) snprintf(ifade, sizeof(ifade), "win");
	else if (strncmp(p, "WINDOWS ", 8) == 0) snprintf(ifade, sizeof(ifade), "win+%s", p + 8);
	else if (strncmp(p, "CTRL ", 5) == 0) snprintf(ifade, sizeof(ifade), "ctrl+%s", p + 5);
	else if (strncmp(p, "ALT ", 4) == 0) snprintf(ifade, sizeof(ifade), "alt+%s", p + 4);
	else if (strncmp(p, "SHIFT ", 6) == 0) snprintf(ifade, sizeof(ifade), "shift+%s", p + 6);
	else if (p[0] == 'F' && isdigit((unsigned char)p[1])) {
		snprintf(ifade, sizeof(ifade), "f%s", p + 1);
	} else {
		return -4;
	}
	for (char *q = ifade; *q; q++) *q = (char)tolower((unsigned char)*q);
	if (kuru) return 0;
	if (uibc) {
		char cmd[128];
		snprintf(cmd, sizeof(cmd), "tus %s", ifade);
		return uibc_gonder(cmd);
	}
	const char *av[] = { "/usr/local/bin/kk-hid", "tus", ifade, NULL };
	return calistir_komut(av);
}

static int hid_calistir(const char *ad, const char *hedef)
{
	if (!guvenli_dosya_ad(ad)) {
		printf("SONUC|HATA|Gecersiz dosya adi\n");
		return 2;
	}
	if (!hid_anahtar_acik()) {
		printf("SONUC|KILITLI|Gonderim guvenlik anahtari kapali\n");
		return 3;
	}
	int uibc = (hedef && strcmp(hedef, "uibc") == 0);
	char yol[256], satir[256];
	snprintf(yol, sizeof(yol), "%s/%s", env_or("KK_HID_DIR", HID_DIR_DEFAULT), ad);
	FILE *f = fopen(yol, "r");
	if (!f) {
		printf("SONUC|HATA|Dosya bulunamadi\n");
		return 1;
	}
	int top_ms = 0, adim = 0;
	/* Once kuru dogrulama: yasak komut (SysRq) veya asiri sure varsa hic baslama */
	while (fgets(satir, sizeof(satir), f)) {
		int r = ducky_satir_uygula(satir, uibc, 1, &top_ms);
		if (r < 0) {
			fclose(f);
			printf("SONUC|HATA|Yasak veya gecersiz satir (%d)\n", r);
			return 4;
		}
	}
	rewind(f);
	top_ms = 0;
	while (fgets(satir, sizeof(satir), f)) {
		int r = ducky_satir_uygula(satir, uibc, 0, &top_ms);
		if (r < 0) {
			fclose(f);
			printf("SONUC|HATA|Gonderim hatasi (adim %d, hedef=%s)\n", adim + 1, uibc ? "UIBC" : "USB HID");
			return 5;
		}
		adim++;
	}
	fclose(f);
	printf("SONUC|TAMAM|%s (%d satir -> %s)\n", ad, adim, uibc ? "Win+K UIBC" : "USB HID");
	return 0;
}

/* --- D2: Wi-Fi kesif panosu v3 (yalniz dinleme; kendi MAC'imiz YOK; kanal dolulugu + guvenlik uyarilari) --- */
static int freq_to_kanal(int f)
{
	if (f >= 2412 && f <= 2472) return (f - 2407) / 5;
	if (f == 2484) return 14;
	if (f >= 5180 && f <= 5825) return (f - 5000) / 5;
	return 0;
}

static const char *guv_sinif(const char *flags)
{
	if (!flags) return "Acik";
	if (strstr(flags, "SAE")) return "WPA3";
	if (strstr(flags, "WPA2")) return "WPA2";
	if (strstr(flags, "WPA-")) return "WPA";
	if (strstr(flags, "WEP")) return "WEP";
	return "Acik";
}

struct wifi_satir {
	char ssid[64];
	int kanal;
	int bant;
	int rssi;
	char guv[12];
	char uyari[40];
};

static int en_bos_kanal_24(const int ksay[15])
{
	static const int aday[3] = { 1, 6, 11 };
	int best = 6, best_skor = 1000000;
	for (int i = 0; i < 3; i++) {
		int c = aday[i], skor = 0;
		for (int k = 1; k <= 13; k++) {
			int d = k > c ? k - c : c - k;
			if (d == 0) skor += ksay[k] * 4;
			else if (d <= 2) skor += ksay[k] * 2;
			else if (d <= 4) skor += ksay[k];
		}
		if (skor < best_skor) { best_skor = skor; best = c; }
	}
	return best;
}

static int en_bos_kanal_5(const struct wifi_satir *ag, int n)
{
	static const int aday[] = { 36, 40, 44, 48, 149, 153, 157, 161 };
	int best = 36, best_s = 1000000;
	for (size_t i = 0; i < sizeof(aday) / sizeof(aday[0]); i++) {
		int s = 0;
		for (int j = 0; j < n; j++)
			if (ag[j].bant == 5 && ag[j].kanal == aday[i]) s++;
		if (s < best_s) { best_s = s; best = aday[i]; }
	}
	return best;
}

static void wifi_bagli_bilgi_bas(void)
{
	FILE *f = popen("iw dev wlan0 link 2>/dev/null", "r");
	if (!f) return;
	char s[256];
	int freq = 0, rssi = -127;
	char hiz[32] = "-", gen[16] = "20 MHz";
	int bagli = 0;
	while (fgets(s, sizeof(s), f)) {
		if (strstr(s, "Connected to")) bagli = 1;
		char *p;
		if ((p = strstr(s, "freq:")) != NULL) freq = atoi(p + 5);
		if ((p = strstr(s, "signal:")) != NULL) rssi = atoi(p + 7);
		if ((p = strstr(s, "tx bitrate:")) != NULL) {
			p += 11; while (*p == ' ') p++;
			snprintf(hiz, sizeof(hiz), "%.24s", p);
			hiz[strcspn(hiz, "\r\n")] = 0;
			if (strstr(p, "80MHz")) snprintf(gen, sizeof(gen), "80 MHz");
			else if (strstr(p, "40MHz")) snprintf(gen, sizeof(gen), "40 MHz");
		}
	}
	pclose(f);
	if (bagli && freq > 0)
		printf("WIFI_BAGLI|%d|%s|%s|%d|%s\n",
		       freq_to_kanal(freq), freq >= 4900 ? "5 GHz" : "2,4 GHz", gen, rssi, hiz);
}

static int wifi_kesif(int pasif)
{
	if (!pasif) {
		FILE *pf = popen("pidof kk-mice-e3 2>/dev/null", "r");
		char b[32] = "";
		if (pf) {
			if (fgets(b, sizeof(b), pf) && isdigit((unsigned char)b[0]))
				pasif = 1;
			pclose(pf);
		}
	}
	if (!pasif) {
		const char *av[] = { "/usr/sbin/wpa_cli", "-p", "/run/kk-wifi", "-i", "wlan0", "scan", NULL };
		calistir_komut(av);
		usleep(1200000);
	}
	wifi_bagli_bilgi_bas();

	FILE *f = popen("/usr/sbin/wpa_cli -p /run/kk-wifi -i wlan0 scan_results 2>/dev/null", "r");
	if (!f) return 1;

	struct wifi_satir ag[48];
	int n = 0;
	int k24[15] = { 0 };
	char satir[512];
	while (fgets(satir, sizeof(satir), f)) {
		if (strncmp(satir, "bssid", 5) == 0) continue;
		satir[strcspn(satir, "\r\n")] = 0;
		char *t1 = strchr(satir, '\t'); if (!t1) continue;
		char *t2 = strchr(t1 + 1, '\t'); if (!t2) continue;
		char *t3 = strchr(t2 + 1, '\t'); if (!t3) continue;
		char *t4 = strchr(t3 + 1, '\t'); if (!t4) continue;
		int freq = atoi(t1 + 1);
		int rssi = atoi(t2 + 1);
		*t4 = 0;
		const char *flags = t3 + 1;
		const char *ssid = t4 + 1;
		if (!*ssid) ssid = "(Gizli ag)";
		int kan = freq_to_kanal(freq);
		int bnt = (freq >= 4900) ? 5 : 2;
		const char *guv = guv_sinif(flags);
		if (bnt == 2 && kan >= 1 && kan <= 14) k24[kan]++;

		int idx = -1;
		for (int i = 0; i < n; i++) {
			if (strcmp(ag[i].ssid, ssid) == 0 && ag[i].bant == bnt) {
				idx = i;
				break;
			}
		}
		if (idx >= 0) {
			if (strcmp(ag[idx].guv, guv) != 0)
				snprintf(ag[idx].uyari, sizeof(ag[idx].uyari), "Farkli guvenlikli ayni ad!");
			if (rssi > ag[idx].rssi) {
				ag[idx].rssi = rssi;
				ag[idx].kanal = kan;
			}
		} else if (n < 48) {
			memset(&ag[n], 0, sizeof(ag[n]));
			snprintf(ag[n].ssid, sizeof(ag[n].ssid), "%s", ssid);
			for (char *p = ag[n].ssid; *p; p++) if (*p == '|') *p = ' ';
			ag[n].kanal = kan;
			ag[n].bant = bnt;
			ag[n].rssi = rssi;
			snprintf(ag[n].guv, sizeof(ag[n].guv), "%s", guv);
			if (!strcmp(guv, "Acik"))
				snprintf(ag[n].uyari, sizeof(ag[n].uyari), "Acik ag");
			else if (!strcmp(guv, "WEP") || !strcmp(guv, "WPA"))
				snprintf(ag[n].uyari, sizeof(ag[n].uyari), "Eski sifreleme");
			n++;
		}
	}
	pclose(f);

	int uyari_say = 0;
	for (int i = 0; i < n; i++) {
		for (int j = i + 1; j < n; j++) {
			if (strcmp(ag[i].ssid, "(Gizli ag)") != 0 &&
			    strcmp(ag[i].ssid, ag[j].ssid) == 0 &&
			    strcmp(ag[i].guv, ag[j].guv) != 0) {
				snprintf(ag[i].uyari, sizeof(ag[i].uyari), "Farkli guvenlikli ayni ad!");
				snprintf(ag[j].uyari, sizeof(ag[j].uyari), "Farkli guvenlikli ayni ad!");
			}
		}
		if (ag[i].uyari[0]) uyari_say++;
	}

	for (int i = 0; i < n; i++)
		for (int j = i + 1; j < n; j++)
			if (ag[j].rssi > ag[i].rssi) {
				struct wifi_satir tmp = ag[i];
				ag[i] = ag[j];
				ag[j] = tmp;
			}

	int bos24 = en_bos_kanal_24(k24);
	int bos5 = en_bos_kanal_5(ag, n);
	printf("WIFI_OZET|%d|%d|%d|%d\n", n, bos24, bos5, uyari_say);
	printf("WIFI_KANAL24|1:%d,6:%d,11:%d\n", k24[1], k24[6], k24[11]);
	for (int i = 0; i < n && i < 24; i++)
		printf("WIFI|%s|%d|%s|%d|%s|%s\n",
		       ag[i].ssid, ag[i].kanal,
		       ag[i].bant == 5 ? "5 GHz" : "2,4 GHz",
		       ag[i].rssi, ag[i].guv, ag[i].uyari);
	return 0;
}

static int wifi_bul(const char *hedef_ssid)
{
	if (!hedef_ssid || !*hedef_ssid) return 2;
	FILE *f = popen("/usr/sbin/wpa_cli -p /run/kk-wifi -i wlan0 scan_results 2>/dev/null", "r");
	if (!f) return 1;
	int best_rssi = -127, best_bant = 2, best_kan = 0;
	char satir[512];
	while (fgets(satir, sizeof(satir), f)) {
		if (strncmp(satir, "bssid", 5) == 0) continue;
		satir[strcspn(satir, "\r\n")] = 0;
		char *t1 = strchr(satir, '\t'); if (!t1) continue;
		char *t2 = strchr(t1 + 1, '\t'); if (!t2) continue;
		char *t3 = strchr(t2 + 1, '\t'); if (!t3) continue;
		char *t4 = strchr(t3 + 1, '\t'); if (!t4) continue;
		int freq = atoi(t1 + 1), rssi = atoi(t2 + 1);
		const char *ssid = t4 + 1;
		if (strcmp(ssid, hedef_ssid) == 0 && rssi > best_rssi) {
			best_rssi = rssi;
			best_bant = freq >= 4900 ? 5 : 2;
			best_kan = freq_to_kanal(freq);
		}
	}
	pclose(f);
	if (best_rssi > -127)
		printf("WIFI_BUL|%s|%d|%s|%d\n", hedef_ssid, best_rssi, best_bant == 5 ? "5 GHz" : "2,4 GHz", best_kan);
	else
		printf("WIFI_BUL|%s|--|-|0\n", hedef_ssid);
	return 0;
}

/* --- D3: BLE tarayici v3 (yalniz dinleme; uretici/tur + kisa kimlik; gecmis tutulmaz) --- */
static const char *ble_uretici_ad(unsigned int cid)
{
	switch (cid) {
	case 0x004C: return "Apple";
	case 0x0075: return "Samsung";
	case 0x0006: return "Microsoft";
	case 0x00E0: return "Google";
	case 0x027D: return "Huawei";
	case 0x038F: return "Xiaomi";
	case 0x0059: return "Nordic";
	case 0x000F: return "Broadcom";
	case 0x000A: return "Qualcomm";
	case 0x0157: return "Huami/Amazfit";
	case 0x0087: return "Garmin";
	case 0x012D: return "Sony";
	default: return "";
	}
}

static const char *ble_tur_tahmin(const char *icon, const char *ad, unsigned int cid)
{
	if (icon && *icon) {
		if (strstr(icon, "audio-head") || strstr(icon, "headset")) return "Kulaklık";
		if (strstr(icon, "audio-card") || strstr(icon, "speaker")) return "Hoparlör";
		if (strstr(icon, "phone")) return "Telefon";
		if (strstr(icon, "computer")) return "Bilgisayar";
		if (strstr(icon, "watch")) return "Saat";
		if (strstr(icon, "input-keyboard")) return "Klavye";
		if (strstr(icon, "input-mouse")) return "Fare";
	}
	if (ad && *ad) {
		if (strstr(ad, "Buds") || strstr(ad, "AirPods") || strstr(ad, "Pods") || strstr(ad, "FreeBuds")) return "Kulaklık";
		if (strstr(ad, "Watch") || strstr(ad, "Band") || strstr(ad, "Fit")) return "Saat / Bileklik";
		if (strstr(ad, "TV")) return "Televizyon";
		if (strstr(ad, "iPhone") || strstr(ad, "Galaxy") || strstr(ad, "Redmi") || strstr(ad, "Pixel")) return "Telefon";
		if (strstr(ad, "MacBook") || strstr(ad, "Laptop") || strstr(ad, "PC")) return "Bilgisayar";
	}
	if (cid == 0x004C) return "Apple cihaz";
	if (cid == 0x0075) return "Samsung cihaz";
	if (cid == 0x0006) return "Windows/PC";
	if (cid == 0x027D) return "Huawei cihaz";
	return "BLE aksesuar";
}

#define BLE_AD_CONF "/var/lib/kk-arac/ble-adlar.conf"

static void ble_ozel_ad_bul(const char *kisa_id, char *out, size_t osz)
{
	out[0] = 0;
	FILE *f = fopen(env_or("KK_BLE_AD_CONF", BLE_AD_CONF), "r");
	if (!f) return;
	char s[128];
	while (fgets(s, sizeof(s), f)) {
		s[strcspn(s, "\r\n")] = 0;
		char *eq = strchr(s, '=');
		if (eq) {
			*eq = 0;
			if (!strcmp(s, kisa_id)) {
				snprintf(out, osz, "%s", eq + 1);
				break;
			}
		}
	}
	fclose(f);
}

static void ble_kisa_uret(const char *mac, char kisa[5])
{
	/* Yalnız son 2 oktetin noktasız 4 hex karakteri (MAC adresi degil, yerel eslestirme etiketi) */
	if (mac && strlen(mac) >= 17) {
		kisa[0] = (char)toupper((unsigned char)mac[12]);
		kisa[1] = (char)toupper((unsigned char)mac[13]);
		kisa[2] = (char)toupper((unsigned char)mac[15]);
		kisa[3] = (char)toupper((unsigned char)mac[16]);
		kisa[4] = 0;
	} else {
		snprintf(kisa, 5, "0000");
	}
}

static int ble_ad_ver(const char *kisa_id, const char *yeni_ad)
{
	size_t kl = kisa_id ? strlen(kisa_id) : 0;
	if (!kisa_id || (kl != 4 && kl != 5) || !yeni_ad || !*yeni_ad) return 2;
	mkdir("/var/lib/kk-arac", 0755);
	const char *yol = env_or("KK_BLE_AD_CONF", BLE_AD_CONF);
	char satirlar[64][128];
	int n = 0, buldu = 0;
	FILE *f = fopen(yol, "r");
	if (f) {
		while (n < 63 && fgets(satirlar[n], sizeof(satirlar[0]), f)) {
			satirlar[n][strcspn(satirlar[n], "\r\n")] = 0;
			if (strncmp(satirlar[n], kisa_id, kl) == 0 && satirlar[n][kl] == '=') {
				snprintf(satirlar[n], sizeof(satirlar[0]), "%s=%.48s", kisa_id, yeni_ad);
				buldu = 1;
			}
			n++;
		}
		fclose(f);
	}
	if (!buldu && n < 64)
		snprintf(satirlar[n++], sizeof(satirlar[0]), "%s=%.48s", kisa_id, yeni_ad);
	f = fopen(yol, "w");
	if (!f) return 1;
	for (int i = 0; i < n; i++) fprintf(f, "%s\n", satirlar[i]);
	fclose(f);
	printf("BLE_AD_TAMAM|%s|%s\n", kisa_id, yeni_ad);
	return 0;
}

static void ble_satir_ekle(const char *mac, const char *ad_in, int rssi_in,
			   char maclar[][20], char adlar[][128], int *rssilar, int *n, int maks)
{
	if (!mac || strlen(mac) != 17) return;
	for (int i = 0; i < *n; i++) {
		if (!strcasecmp(maclar[i], mac)) {
			if (ad_in && ad_in[0] && !mac_benzeri_mi(ad_in) &&
			    (!adlar[i][0] || mac_benzeri_mi(adlar[i])))
				snprintf(adlar[i], 128, "%.120s", ad_in);
			if (rssi_in > -127 && rssi_in < 20)
				rssilar[i] = rssi_in;
			return;
		}
	}
	if (*n >= maks) return;
	snprintf(maclar[*n], 20, "%.17s", mac);
	snprintf(adlar[*n], 128, "%.120s", ad_in ? ad_in : "");
	rssilar[*n] = (rssi_in > -127 && rssi_in < 20) ? rssi_in : -127;
	(*n)++;
}

static int ble_ozellik_satiri_mi(const char *s)
{
	static const char *const on_ek[] = {
		"RSSI:", "TxPower:", "ManufacturerData", "ServiceData",
		"UUIDs:", "Flags:", "Connected:", "Paired:", "Trusted:",
		"LegacyPairing:", "Modalias:", "Class:", "Icon:", "Appearance:",
		"AdvertisingFlags:", "AdvertisingData", "ServicesResolved:",
		"WakeAllowed:", "Bonded:", "Blocked:", NULL
	};
	for (int i = 0; on_ek[i]; i++)
		if (strncmp(s, on_ek[i], strlen(on_ek[i])) == 0) return 1;
	return 0;
}

struct ble_kayit {
	char ad[128];
	char kisa[5];
	char tur[48];
	char uret[32];
	int rssi;
	int adli;
};

static int ble_kayit_cmp(const void *a, const void *b)
{
	const struct ble_kayit *ka = (const struct ble_kayit *)a;
	const struct ble_kayit *kb = (const struct ble_kayit *)b;
	if (ka->adli != kb->adli) return kb->adli - ka->adli; /* adli olanlar ustte */
	if (ka->rssi != kb->rssi) return kb->rssi - ka->rssi; /* guclu RSSI ustte */
	return strcmp(ka->ad, kb->ad);
}

static int ble_tara_ic(const char *filtre_kisa_id)
{
	if (access("/sys/class/bluetooth/hci0", F_OK) != 0) {
		if (!filtre_kisa_id) {
			/* G186-D3: BT kapaliysa Araçlar'dan tarama once BT'yi otomatik acar */
			const char *bt_bin = env_or("KK_BT_ARAC", "/usr/local/sbin/kk-bt-yonet");
			if (access(bt_bin, X_OK) == 0) {
				const char *av[] = { bt_bin, "ac", NULL };
				calistir_komut(av);
				for (int w = 0; w < 20 && access("/sys/class/bluetooth/hci0", F_OK) != 0; w++)
					usleep(200000);
			}
		}
		if (access("/sys/class/bluetooth/hci0", F_OK) != 0) {
			printf("BLE_DURUM|KAPALI|Bluetooth acilamadi\n");
			return 0;
		}
	}
	char maclar[32][20];
	char adlar[32][128];
	int rssilar[32];
	int bn = 0;

	/* G183 E.5: 'scan le' yerine 'scan on' (BR/EDR + BLE birlikte) + canli [NEW]/[CHG] yakalama */
	const char *scmd = filtre_kisa_id
		? "timeout 3 bluetoothctl --timeout 2 scan on </dev/null 2>/dev/null"
		: "timeout 7 bluetoothctl --timeout 5 scan on </dev/null 2>/dev/null";
	FILE *fs = popen(scmd, "r");
	if (fs) {
		char satir[256];
		while (fgets(satir, sizeof(satir), fs)) {
			char *dv = strstr(satir, "Device ");
			if (!dv) continue;
			char mac[32] = "", kalan[128] = "";
			if (sscanf(dv + 7, "%31s %127[^\r\n]", mac, kalan) >= 1) {
				int rssi_v = -127;
				const char *ad_v = kalan;
				if (strncmp(kalan, "RSSI:", 5) == 0) {
					char *par = strchr(kalan, '(');
					rssi_v = par ? atoi(par + 1) : (int)strtol(kalan + 5, NULL, 0);
					ad_v = "";
				} else if (strncmp(kalan, "Name: ", 6) == 0) {
					ad_v = kalan + 6;
				} else if (strncmp(kalan, "Alias: ", 7) == 0) {
					ad_v = kalan + 7;
				} else if (ble_ozellik_satiri_mi(kalan)) {
					ad_v = "";
				}
				ble_satir_ekle(mac, ad_v, rssi_v, maclar, adlar, rssilar, &bn, 32);
			}
		}
		pclose(fs);
	}
	FILE *f = popen("timeout 4 bluetoothctl devices </dev/null 2>/dev/null", "r");
	if (f) {
		char satir[256];
		while (fgets(satir, sizeof(satir), f)) {
			char *dv = strstr(satir, "Device ");
			if (!dv) continue;
			char mac[32] = "", ad[128] = "";
			if (sscanf(dv + 7, "%31s %127[^\r\n]", mac, ad) >= 1)
				ble_satir_ekle(mac, ad, -127, maclar, adlar, rssilar, &bn, 32);
		}
		pclose(f);
	}

	struct ble_kayit kay[32];
	int say = 0;
	for (int i = 0; i < bn && say < 24; i++) {
		char kisa[5], ad[128];
		ble_kisa_uret(maclar[i], kisa);
		if (filtre_kisa_id && strcmp(kisa, filtre_kisa_id) != 0) continue;
		snprintf(ad, sizeof(ad), "%.120s", adlar[i]);

		char cmd[96], b[256], icon[48] = "";
		int rssi = rssilar[i];
		unsigned int cid = 0;
		snprintf(cmd, sizeof(cmd), "timeout 2 bluetoothctl info %.17s </dev/null 2>/dev/null", maclar[i]);
		FILE *fi = popen(cmd, "r");
		if (fi) {
			while (fgets(b, sizeof(b), fi)) {
				char *p;
				if ((p = strstr(b, "RSSI:")) != NULL) {
					char *par = strchr(p, '(');
					if (par) rssi = atoi(par + 1);
					else rssi = (int)strtol(p + 5, NULL, 0);
				} else if ((p = strstr(b, "Icon:")) != NULL) {
					sscanf(p + 5, " %47s", icon);
				} else if ((p = strstr(b, "ManufacturerData Key:")) != NULL) {
					cid = (unsigned int)strtoul(p + 21, NULL, 0);
				} else if ((p = strstr(b, "Name:")) != NULL && (!ad[0] || mac_benzeri_mi(ad))) {
					p += 5;
					while (*p == ' ' || *p == '\t') p++;
					p[strcspn(p, "\r\n")] = 0;
					if (*p && !mac_benzeri_mi(p))
						snprintf(ad, sizeof(ad), "%.120s", p);
				}
			}
			pclose(fi);
		}
		char ozel[64];
		ble_ozel_ad_bul(kisa, ozel, sizeof(ozel));
		const char *uret = ble_uretici_ad(cid);
		const char *tur = ble_tur_tahmin(icon, ad, cid);
		int adli = 0;
		if (ozel[0]) {
			snprintf(ad, sizeof(ad), "%s", ozel);
			adli = 1;
		} else if (ad[0] && !mac_benzeri_mi(ad)) {
			adli = 1;
		} else {
			if (uret[0]) snprintf(ad, sizeof(ad), "%s %s", uret, tur);
			else snprintf(ad, sizeof(ad), "Adsız cihaz (%s)", kisa);
			adli = 0;
		}
		for (char *p = ad; *p; p++) if (*p == '|') *p = ' ';
		if (filtre_kisa_id) {
			printf("BLE_BUL|%s|%s|%d|%s\n", ad, kisa, rssi, tur);
			say++;
			break;
		}
		snprintf(kay[say].ad, sizeof(kay[say].ad), "%s", ad);
		snprintf(kay[say].kisa, sizeof(kay[say].kisa), "%s", kisa);
		snprintf(kay[say].tur, sizeof(kay[say].tur), "%s", tur);
		snprintf(kay[say].uret, sizeof(kay[say].uret), "%s", uret[0] ? uret : "-");
		kay[say].rssi = rssi;
		kay[say].adli = adli;
		say++;
	}
	if (!filtre_kisa_id && say > 0) {
		qsort(kay, (size_t)say, sizeof(kay[0]), ble_kayit_cmp);
		for (int i = 0; i < say; i++) {
			if (kay[i].rssi > -127)
				printf("BLE|%s|%d dBm|%s|%s|%s|%s\n",
				       kay[i].ad, kay[i].rssi, kay[i].tur, kay[i].uret,
				       kay[i].kisa, kay[i].adli ? "ADLI" : "ADSIZ");
			else
				printf("BLE|%s|--|%s|%s|%s|%s\n",
				       kay[i].ad, kay[i].tur, kay[i].uret,
				       kay[i].kisa, kay[i].adli ? "ADLI" : "ADSIZ");
		}
	}
	if (say == 0) {
		if (filtre_kisa_id)
			printf("BLE_BUL|Bulunamadi|%s|-127|-\n", filtre_kisa_id);
		else
			printf("BLE_DURUM|BOS|Cevrede Bluetooth cihazi bulunamadi\n");
	}
	return 0;
}

static int ble_tara(void) { return ble_tara_ic(NULL); }

/* --- D4: Ag arac seti v3 --- */
static int tcp_port_durum(const char *ip, int port, int timeout_ms)
{
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
	if (fd < 0) return -1;
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) { close(fd); return -1; }
	int r = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
	if (r == 0) { close(fd); return 1; }
	if (errno == ECONNREFUSED) { close(fd); return 0; }
	if (errno == ENETUNREACH || errno == EHOSTUNREACH) { close(fd); return -1; }
	if (errno != EINPROGRESS) { close(fd); return -1; }
	struct pollfd pfd = { .fd = fd, .events = POLLOUT };
	int pr = poll(&pfd, 1, timeout_ms);
	int res = -2;
	if (pr > 0) {
		int err = 0;
		socklen_t el = sizeof(err);
		if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) == 0) {
			if (err == 0) res = 1;
			else if (err == ECONNREFUSED) res = 0;
			else if (err == ENETUNREACH || err == EHOSTUNREACH) res = -1;
			else res = -2;
		}
	}
	close(fd);
	return res;
}

static int tailscale_ip_mi(const char *ip)
{
	unsigned int a = 0, b = 0, c = 0, d = 0;
	if (sscanf(ip, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return 0;
	return (a == 100 && b >= 64 && b <= 127);
}

static int arayuz_var_mi(const char *ifname)
{
	char p[96];
	snprintf(p, sizeof(p), "/sys/class/net/%s", ifname);
	return access(p, F_OK) == 0;
}

static void arayuz_ip4_al(const char *ifname, char *out, size_t osz)
{
	out[0] = 0;
	char cmd[128];
	snprintf(cmd, sizeof(cmd), "ip -4 -br addr show dev %s 2>/dev/null", ifname);
	FILE *f = popen(cmd, "r");
	if (!f) return;
	char s[256];
	if (fgets(s, sizeof(s), f)) {
		char *p = s;
		int col = 0;
		while (*p) {
			while (*p == ' ' || *p == '\t') p++;
			if (!*p) break;
			if (col == 2) {
				size_t k = 0;
				while (p[k] && p[k] != '/' && p[k] != ' ' && p[k] != '\n' && k + 1 < osz) {
					out[k] = p[k]; k++;
				}
				out[k] = 0;
				break;
			}
			while (*p && *p != ' ' && *p != '\t') p++;
			col++;
		}
	}
	pclose(f);
}

static int guvenilir_ag_mi(char *wlan_ip, size_t wsz, char *gw_out, size_t gsz)
{
	if (wlan_ip && wsz) arayuz_ip4_al("wlan0", wlan_ip, wsz);
	if (gw_out && gsz) {
		gw_out[0] = 0;
		FILE *f = popen("ip -4 route show default dev wlan0 2>/dev/null", "r");
		if (f) {
			char s[256];
			if (fgets(s, sizeof(s), f)) {
				char *v = strstr(s, "via ");
				if (v) sscanf(v + 4, "%31s", gw_out);
			}
			pclose(f);
		}
	}
	const char *gconf = env_or("KK_GUVENILIR_AG", "/etc/kk-guvenilir-ag");
	char on_ek[32] = "";
	FILE *fc = fopen(gconf, "r");
	if (fc) {
		char sat[64];
		while (fgets(sat, sizeof(sat), fc)) {
			sat[strcspn(sat, "\r\n ")] = 0;
			if (!sat[0] || sat[0] == '#') continue;
			snprintf(on_ek, sizeof(on_ek), "%.30s", sat);
			break;
		}
		fclose(fc);
	}
	if (on_ek[0] && strcmp(on_ek, "0.0.0.") != 0 &&
	    wlan_ip && wlan_ip[0] && strncmp(wlan_ip, on_ek, strlen(on_ek)) == 0)
		return 1;
	char uip[32];
	arayuz_ip4_al("usb0", uip, sizeof(uip));
	if (uip[0] && strncmp(uip, "172.16.42.", 10) == 0 && (!wlan_ip || !wlan_ip[0]))
		return 1;
	return 0;
}

static const char *oui_uretici(const char *mac)
{
	if (!mac || strlen(mac) < 8) return "Bilinmiyor";
	char p[10];
	for (int i = 0; i < 8; i++) p[i] = (char)toupper((unsigned char)mac[i]);
	p[8] = 0;
	static const struct { const char *pre; const char *ad; } tab[] = {
		{ "D8:BB:C1", "Masaustu-PC" }, { "4C:CC:6A", "Masaustu-PC" }, { "00:D8:61", "Masaustu-PC" },
		{ "80:FA:5B", "Clevo" }, { "B0:25:AA", "Clevo" },
		{ "98:FA:9B", "Lenovo" }, { "54:E1:AD", "Lenovo" }, { "C8:5B:76", "Lenovo" },
		{ "E4:5F:01", "Raspberry Pi" }, { "B8:27:EB", "Raspberry Pi" }, { "DC:A6:32", "Raspberry Pi" },
		{ "24:DA:33", "Huawei" }, { "00:E0:FC", "Huawei" }, { "48:46:FB", "Huawei" },
		{ "3C:5A:B4", "Google" }, { "F4:F5:D8", "Google" },
		{ "AC:DE:48", "Apple" }, { "A4:83:E7", "Apple" }, { "F0:18:98", "Apple" },
		{ "00:1A:2B", "Samsung" }, { "C0:BD:D1", "Samsung" }, { "84:25:DB", "Samsung" },
		{ "34:CE:00", "Xiaomi" }, { "64:B4:73", "Xiaomi" },
		{ "50:C7:BF", "TP-Link" }, { "C0:25:E9", "TP-Link" },
		{ "00:1B:21", "Intel" }, { "3C:F0:11", "Intel" }, { "A4:C3:F0", "Intel" }, { "8C:EC:4B", "Dell" },
		{ "04:D4:C4", "ASUS" }, { "1C:87:2C", "ASUS" }, { "74:D0:2B", "ASUS" },
		{ "24:0A:C4", "Espressif" }, { "30:AE:A4", "Espressif" },
		{ "00:E0:4C", "Realtek" }, { "52:54:00", "QEMU/VM" }
	};
	for (size_t i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
		if (!strcmp(p, tab[i].pre)) return tab[i].ad;
	return "Yerel cihaz";
}

static int kendi_makine_adi(const char *ad)
{
	if (!ad || !ad[0] || strlen(ad) > 24) return 0;
	for (const char *p = ad; *p; p++) {
		unsigned char c = (unsigned char)*p;
		if (!(isalnum(c) || c == '-' || c == '_')) return 0;
	}
	return 1;
}

static int conf_ip_ad_bul(const char *ip, char *etiket, size_t esz)
{
	const char *confs[2] = { env_or("KK_PC_LAN_CONF", "/etc/kk-pc-lan.conf"),
				 env_or("KK_PC_CONF", PC_CONF_DEFAULT) };
	for (int ci = 0; ci < 2; ci++) {
		FILE *f = fopen(confs[ci], "r");
		if (!f) continue;
		char s[256];
		while (fgets(s, sizeof(s), f)) {
			s[strcspn(s, "\r\n")] = 0;
			if (!s[0] || s[0] == '#') continue;
			char *eq = strchr(s, '=');
			if (!eq) continue;
			*eq = 0;
			const char *u = eq + 1;
			if (strncmp(u, "http://", 7) == 0) u += 7;
			else if (strncmp(u, "https://", 8) == 0) u += 8;
			char cip[32] = "";
			int k = 0;
			while (u[k] && u[k] != ':' && u[k] != '/' && k < 31) { cip[k] = u[k]; k++; }
			cip[k] = 0;
			if (!strcmp(cip, ip) && kendi_makine_adi(s)) {
				snprintf(etiket, esz, "%.24s", s);
				fclose(f);
				return 1;
			}
		}
		fclose(f);
	}
	return 0;
}

static void bilinen_ad_esle(const char *ip, const char *host, const char *uret, char *etiket, size_t esz)
{
	if (ip && conf_ip_ad_bul(ip, etiket, esz))
		return;
	if (host && *host) {
		snprintf(etiket, esz, "%.32s", host);
		return;
	}
	snprintf(etiket, esz, "%s", (uret && *uret) ? uret : "Cihaz");
}

static int ag_kontrol(void)
{
	char wip[32] = "", gw[32] = "";
	int guv = guvenilir_ag_mi(wip, sizeof(wip), gw, sizeof(gw));
	int ts_var = arayuz_var_mi("tailscale0");
	printf("AG_GUVENILIR|%d|%s|%s|%d\n", guv, wip[0] ? wip : "-", gw[0] ? gw : "-", ts_var);

	struct { char ad[24]; char ip[32]; int portlar[5]; int pn; } hedef[10];
	int hn = 0;

	snprintf(hedef[hn].ad, sizeof(hedef[0].ad), "Kara Kutu");
	snprintf(hedef[hn].ip, sizeof(hedef[0].ip), "127.0.0.1");
	hedef[hn].portlar[0] = 2222; hedef[hn].portlar[1] = 7236; hedef[hn].pn = 2; hn++;

	if (guv) {
		if (gw[0]) {
			snprintf(hedef[hn].ad, sizeof(hedef[0].ad), "Ağ Geçidi");
			snprintf(hedef[hn].ip, sizeof(hedef[0].ip), "%s", gw);
			hedef[hn].portlar[0] = 80; hedef[hn].portlar[1] = 443; hedef[hn].portlar[2] = 53;
			hedef[hn].pn = 3; hn++;
		}
		snprintf(hedef[hn].ad, sizeof(hedef[0].ad), "Ana Makine (USB)");
		snprintf(hedef[hn].ip, sizeof(hedef[0].ip), "172.16.42.2");
		hedef[hn].portlar[0] = 22; hedef[hn].portlar[1] = 8600; hedef[hn].pn = 2; hn++;

		const char *confs[2] = { env_or("KK_PC_LAN_CONF", "/etc/kk-pc-lan.conf"),
					 env_or("KK_PC_CONF", PC_CONF_DEFAULT) };
		for (int ci = 0; ci < 2; ci++) {
			FILE *f = fopen(confs[ci], "r");
			if (!f) continue;
			char s[256];
			while (fgets(s, sizeof(s), f) && hn < 10) {
				s[strcspn(s, "\r\n")] = 0;
				if (!s[0] || s[0] == '#') continue;
				char *eq = strchr(s, '=');
				if (!eq) continue;
				*eq = 0;
				if (!kendi_makine_adi(s)) continue;
				int var = 0;
				for (int q = 0; q < hn; q++) if (!strcasecmp(hedef[q].ad, s)) var = 1;
				if (var) continue;
				const char *u = eq + 1;
				if (strncmp(u, "http://", 7) == 0) u += 7;
				else if (strncmp(u, "https://", 8) == 0) u += 8;
				char ip[32] = "";
				int k = 0;
				while (u[k] && u[k] != ':' && u[k] != '/' && k < 31) { ip[k] = u[k]; k++; }
				ip[k] = 0;
				struct in_addr ia;
				if (inet_pton(AF_INET, ip, &ia) != 1) continue;
				snprintf(hedef[hn].ad, sizeof(hedef[0].ad), "%.20s", s);
				snprintf(hedef[hn].ip, sizeof(hedef[0].ip), "%s", ip);
				hedef[hn].portlar[0] = 22; hedef[hn].portlar[1] = 445;
				hedef[hn].portlar[2] = 3389; hedef[hn].portlar[3] = 8600;
				hedef[hn].pn = 4; hn++;
			}
			fclose(f);
		}
	}

	for (int i = 0; i < hn; i++) {
		if (tailscale_ip_mi(hedef[i].ip) && !ts_var) {
			printf("AG|%s|%s|AGDA_YOK|Tailscale yok (LAN adresi gerekli)\n",
			       hedef[i].ad, hedef[i].ip);
			continue;
		}
		char acik[96] = "";
		int n_acik = 0, n_kapali = 0, n_ulas = 0;
		for (int j = 0; j < hedef[i].pn; j++) {
			int d = tcp_port_durum(hedef[i].ip, hedef[i].portlar[j], 280);
			if (d == 1) {
				n_acik++;
				char pb[16];
				snprintf(pb, sizeof(pb), "%s%d", acik[0] ? "," : "", hedef[i].portlar[j]);
				strncat(acik, pb, sizeof(acik) - strlen(acik) - 1);
			} else if (d == 0) {
				n_kapali++;
			} else if (d == -1) {
				n_ulas++;
			}
		}
		const char *dur = n_acik > 0 ? "ACIK" :
				  (n_kapali > 0 ? "PORT_KAPALI" :
				  (n_ulas > 0 ? "ULASILAMIYOR" : "AGDA_YOK"));
		printf("AG|%s|%s|%s|%s\n", hedef[i].ad, hedef[i].ip, dur,
		       n_acik > 0 ? acik :
		       (n_kapali > 0 ? "Cihaz açık, port kapalı" :
		       (n_ulas > 0 ? "Ulaşılamıyor" : "Ağda yok")));
	}
	return 0;
}

static int ag_cihazlar(void)
{
	char wip[32] = "", gw[32] = "";
	if (!guvenilir_ag_mi(wip, sizeof(wip), gw, sizeof(gw))) {
		printf("AG_KISITLI|Güvenilir ağ dışında cihaz taraması kapalı (%s)\n", wip[0] ? wip : "bağlı değil");
		return 0;
	}
	char onek[24] = "172.16.42.";
	char *dot = strrchr(wip, '.');
	if (dot && (size_t)(dot - wip) < sizeof(onek) - 2) {
		size_t pl = (size_t)(dot - wip + 1);
		memcpy(onek, wip, pl);
		onek[pl] = 0;
	}
	int ufd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0);
	if (ufd >= 0) {
		struct sockaddr_in sa;
		memset(&sa, 0, sizeof(sa));
		sa.sin_family = AF_INET;
		sa.sin_port = htons(9);
		for (int h = 1; h <= 254; h++) {
			char ip[32];
			snprintf(ip, sizeof(ip), "%s%d", onek, h);
			if (inet_pton(AF_INET, ip, &sa.sin_addr) == 1)
				(void)sendto(ufd, "k", 1, 0, (struct sockaddr *)&sa, sizeof(sa));
		}
		close(ufd);
		usleep(450000);
	}

	mkdir("/run/kk-arac", 0700);
	FILE *wf = fopen("/run/kk-arac/wol-mac.dat", "w");
	if (wf) chmod("/run/kk-arac/wol-mac.dat", 0600);

	FILE *f = fopen("/proc/net/arp", "r");
	if (!f) { if (wf) fclose(wf); return 1; }
	char s[256];
	int say = 0;
	if (fgets(s, sizeof(s), f)) { /* header */ }
	while (fgets(s, sizeof(s), f) && say < 48) {
		char ip[32] = "", hw[16] = "", fl[16] = "", mac[32] = "", mask[16] = "", dev[32] = "";
		if (sscanf(s, "%31s %15s %15s %31s %15s %31s", ip, hw, fl, mac, mask, dev) < 6) continue;
		if (!strcmp(mac, "00:00:00:00:00:00") || strcmp(fl, "0x0") == 0) continue;
		if (strcmp(dev, "wlan0") != 0 && strcmp(dev, "usb0") != 0) continue;
		if (wf) fprintf(wf, "%s %s\n", ip, mac);

		char host[64] = "";
		struct sockaddr_in sa;
		memset(&sa, 0, sizeof(sa));
		sa.sin_family = AF_INET;
		if (inet_pton(AF_INET, ip, &sa.sin_addr) == 1) {
			if (getnameinfo((struct sockaddr *)&sa, sizeof(sa), host, sizeof(host), NULL, 0, NI_NAMEREQD) != 0)
				host[0] = 0;
		}
		const char *uret = oui_uretici(mac);
		char ad[48];
		if (!strcmp(ip, gw)) snprintf(ad, sizeof(ad), "Ağ Geçidi");
		else if (!strcmp(ip, "172.16.42.2")) snprintf(ad, sizeof(ad), "Ana Makine (USB)");
		else bilinen_ad_esle(ip, host, uret, ad, sizeof(ad));
		printf("CIHAZ|%s|%s|%s|simdi\n", ad, ip, uret);
		say++;
	}
	fclose(f);
	if (wf) fclose(wf);
	printf("CIHAZ_OZET|%d\n", say);
	return 0;
}

static int ag_cihaz_detay(const char *ip)
{
	char wip[32] = "", gw[32] = "";
	if (!guvenilir_ag_mi(wip, sizeof(wip), gw, sizeof(gw))) {
		printf("AG_KISITLI|Güvenilir ağ dışında tarama kapalı\n");
		return 0;
	}
	struct in_addr ia;
	if (!ip || inet_pton(AF_INET, ip, &ia) != 1) return 2;
	char cmd[128], pbuf[160] = "Yanıt yok";
	snprintf(cmd, sizeof(cmd), "ping -c 4 -i 0.2 -W 1 %s 2>/dev/null | tail -n 2", ip);
	FILE *fp = popen(cmd, "r");
	if (fp) {
		char l1[128] = "", l2[128] = "";
		if (fgets(l1, sizeof(l1), fp)) l1[strcspn(l1, "\r\n")] = 0;
		if (fgets(l2, sizeof(l2), fp)) l2[strcspn(l2, "\r\n")] = 0;
		if (l2[0] && strstr(l2, "rtt")) snprintf(pbuf, sizeof(pbuf), "%s", l2);
		else if (l1[0]) snprintf(pbuf, sizeof(pbuf), "%s", l1);
		pclose(fp);
	}
	printf("DETAY_PING|%s|%s\n", ip, pbuf);
	static const int portlar[] = { 22, 80, 443, 445, 2222, 3389, 5900, 8080 };
	for (size_t i = 0; i < sizeof(portlar) / sizeof(portlar[0]); i++) {
		int d = tcp_port_durum(ip, portlar[i], 250);
		printf("DETAY_PORT|%d|%s\n", portlar[i],
		       d == 1 ? "ACIK" : (d == 0 ? "PORT_KAPALI" : (d == -1 ? "ULASILAMIYOR" : "AGDA_YOK")));
	}
	return 0;
}

static int ag_wol(const char *ip)
{
	char wip[32] = "", gw[32] = "";
	if (!guvenilir_ag_mi(wip, sizeof(wip), gw, sizeof(gw))) {
		printf("WOL_HATA|Güvenilir ağ dışında WoL kapalı\n");
		return 1;
	}
	FILE *f = fopen("/run/kk-arac/wol-mac.dat", "r");
	if (!f) { printf("WOL_HATA|Önce cihazları tarayın\n"); return 1; }
	char lip[32], mac[32] = "";
	while (fscanf(f, "%31s %31s", lip, mac) == 2) {
		if (!strcmp(lip, ip)) break;
		mac[0] = 0;
	}
	fclose(f);
	unsigned int b[6];
	if (sscanf(mac, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
		printf("WOL_HATA|Cihaz adresi bulunamadı\n");
		return 1;
	}
	unsigned char pkt[102];
	memset(pkt, 0xFF, 6);
	for (int i = 0; i < 16; i++)
		for (int j = 0; j < 6; j++)
			pkt[6 + i * 6 + j] = (unsigned char)b[j];
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) return 1;
	int yes = 1;
	setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(9);
	inet_pton(AF_INET, "255.255.255.255", &sa.sin_addr);
	ssize_t r = sendto(fd, pkt, sizeof(pkt), 0, (struct sockaddr *)&sa, sizeof(sa));
	close(fd);
	if (r == (ssize_t)sizeof(pkt)) printf("WOL_TAMAM|%s uyandırma paketi gönderildi\n", ip);
	else printf("WOL_HATA|Paket gönderilemedi\n");
	return r == (ssize_t)sizeof(pkt) ? 0 : 1;
}

static int ag_internet(void)
{
	char wip[32] = "", gw[32] = "";
	(void)guvenilir_ag_mi(wip, sizeof(wip), gw, sizeof(gw));
	int gw_ok = gw[0] ? (tcp_port_durum(gw, 80, 400) >= 0 || tcp_port_durum(gw, 53, 400) >= 0) : 0;
	struct addrinfo hints, *res = NULL;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	long t0 = mono_ms();
	int dns_ok = (getaddrinfo("one.one.one.one", NULL, &hints, &res) == 0);
	long dns_ms = mono_ms() - t0;
	if (res) freeaddrinfo(res);
	long t1 = mono_ms();
	int dis_ok = (tcp_port_durum("1.1.1.1", 443, 1500) == 1);
	long dis_ms = mono_ms() - t1;
	printf("INET|gw=%d(%s)|dns=%d(%ldms)|dis=%d(%ldms)\n",
	       gw_ok, gw[0] ? gw : "-", dns_ok, dns_ms, dis_ok, dis_ms);
	return 0;
}

static int ag_hiz(void)
{
	char wip[32] = "", gw[32] = "";
	if (!guvenilir_ag_mi(wip, sizeof(wip), gw, sizeof(gw))) {
		printf("HIZ_HATA|Güvenilir ağ dışında hız testi kapalı\n");
		return 0;
	}
	long t0 = mono_ms();
	int usb_ok = (tcp_port_durum("172.16.42.2", 22, 500) >= 0);
	long dt = mono_ms() - t0;
	if (!usb_ok) {
		printf("HIZ_SONUC|Ana Makine USB bağlı değil (172.16.42.2 ulaşılamıyor)\n");
		return 0;
	}
	printf("HIZ_SONUC|Ana Makine (172.16.42.2) erişilebilir · gecikme %ld ms\n", dt);
	return 0;
}

static int guvenilir_ag_yonet(const char *eylem)
{
	char wip[32] = "", gw[32] = "";
	int guv = guvenilir_ag_mi(wip, sizeof(wip), gw, sizeof(gw));
	int ts_var = arayuz_var_mi("tailscale0");
	const char *yol = env_or("KK_GUVENILIR_AG", "/etc/kk-guvenilir-ag");

	if (!eylem || !strcmp(eylem, "durum")) {
		printf("AG_GUVENILIR|%d|%s|%s|%d\n", guv, wip[0] ? wip : "-", gw[0] ? gw : "-", ts_var);
		return 0;
	}
	if (!strcmp(eylem, "ekle")) {
		char pre[32] = "";
		if (wip[0]) {
			const char *d = strrchr(wip, '.');
			if (d && (size_t)(d - wip + 1) < sizeof(pre)) {
				memcpy(pre, wip, (size_t)(d - wip + 1));
				pre[d - wip + 1] = 0;
			}
		}
		if (!pre[0]) { printf("GUV_HATA|Bağlı Wi-Fi ağı yok\n"); return 1; }
		FILE *f = fopen(yol, "w");
		if (!f) { printf("GUV_HATA|Yazılamadı\n"); return 1; }
		fprintf(f, "# Kara Kutu guvenilir ag on eki\n%s\n", pre);
		fclose(f);
		printf("AG_GUVENILIR|1|%s|%s|%d\n", wip, gw[0] ? gw : "-", ts_var);
		return 0;
	}
	if (!strcmp(eylem, "sil")) {
		FILE *f = fopen(yol, "w");
		if (!f) { printf("GUV_HATA|Yazılamadı\n"); return 1; }
		fprintf(f, "# Kara Kutu guvenilir ag kapali\n0.0.0.\n");
		fclose(f);
		printf("AG_GUVENILIR|0|%s|%s|%d\n", wip[0] ? wip : "-", gw[0] ? gw : "-", ts_var);
		return 0;
	}
	return 2;
}

static int ag_yakala(const char *iface)
{
	if (!iface || (strcmp(iface, "wlan0") != 0 && strcmp(iface, "usb0") != 0))
		iface = "wlan0";
	int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_IP));
	if (fd < 0) {
		printf("YAKALA_HATA|Yetki veya arayuz hatasi (%s)\n", iface);
		return 1;
	}
	unsigned int ifi = if_nametoindex(iface);
	if (ifi == 0) {
		close(fd);
		printf("YAKALA_HATA|Arayuz bulunamadi (%s)\n", iface);
		return 1;
	}
	struct sockaddr_ll sll;
	memset(&sll, 0, sizeof(sll));
	sll.sll_family = AF_PACKET;
	sll.sll_ifindex = (int)ifi;
	sll.sll_protocol = htons(ETH_P_IP);
	if (bind(fd, (struct sockaddr *)&sll, sizeof(sll)) < 0) {
		close(fd);
		printf("YAKALA_HATA|Bind hatasi\n");
		return 1;
	}

	long bitis = mono_ms() + 2500L;
	int top = 0, tcp = 0, udp = 0, icmp = 0, dig = 0;
	char son[12][128];
	int sn = 0;

	while (mono_ms() < bitis && top < 150) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		int rem = (int)(bitis - mono_ms());
		if (rem <= 0) break;
		if (poll(&pfd, 1, rem > 200 ? 200 : rem) <= 0) continue;
		unsigned char buf[128];
		ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n < 14 + 20) continue;
		/* Ethernet basligi (14 B, MAC okunmaz!) atlanir -> IPv4 basligi */
		const unsigned char *ip = buf + 14;
		int ihl = (ip[0] & 0x0F) * 4;
		if ((ip[0] >> 4) != 4 || ihl < 20 || n < 14 + ihl) continue;
		unsigned char pr = ip[9];
		const char *p_ad = "IP";
		if (pr == 6) { tcp++; p_ad = "TCP"; }
		else if (pr == 17) { udp++; p_ad = "UDP"; }
		else if (pr == 1) { icmp++; p_ad = "ICMP"; }
		else { dig++; }
		top++;

		if (sn < 12) {
			int sp = 0, dp = 0;
			if ((pr == 6 || pr == 17) && n >= 14 + ihl + 4) {
				sp = (ip[ihl] << 8) | ip[ihl + 1];
				dp = (ip[ihl + 2] << 8) | ip[ihl + 3];
			}
			snprintf(son[sn++], sizeof(son[0]),
				 "PKT|%s|%u.%u.%u.%u:%d -> %u.%u.%u.%u:%d|%zdB",
				 p_ad, ip[12], ip[13], ip[14], ip[15], sp,
				 ip[16], ip[17], ip[18], ip[19], dp, n);
		}
	}
	close(fd);
	printf("YAKALA_OZET|%s|top=%d TCP=%d UDP=%d ICMP=%d diger=%d\n", iface, top, tcp, udp, icmp, dig);
	for (int i = 0; i < sn; i++)
		printf("%s\n", son[i]);
	return 0;
}

/* --- D5: USB Host araclari (salt okunur depolama + USB-seri TTL konsol) --- */
static int usb_depolama(void)
{
	char dev[64] = "";
	for (char c = 'a'; c <= 'd' && !dev[0]; c++) {
		char p1[64], p0[64];
		snprintf(p1, sizeof(p1), "/dev/sd%c1", c);
		snprintf(p0, sizeof(p0), "/dev/sd%c", c);
		if (access(p1, F_OK) == 0) snprintf(dev, sizeof(dev), "%s", p1);
		else if (access(p0, F_OK) == 0) snprintf(dev, sizeof(dev), "%s", p0);
	}
	if (!dev[0]) {
		printf("USBDEP|YOK|Takili USB depolama yok (OTG host gerekir)\n");
		return 0;
	}
	mkdir(USB_RO_MNT, 0755);
	static const char *const fsler[] = { "vfat", "exfat", "ext4", "ntfs3", "iso9660" };
	int ok = 0;
	const char *fs_ok = "";
	for (size_t i = 0; i < sizeof(fsler) / sizeof(fsler[0]); i++) {
		if (mount(dev, USB_RO_MNT, fsler[i],
			  MS_RDONLY | MS_NOEXEC | MS_NOSUID | MS_NODEV, NULL) == 0) {
			ok = 1;
			fs_ok = fsler[i];
			break;
		}
	}
	if (!ok) {
		printf("USBDEP|HATA|%s salt okunur baglanamadi\n", dev);
		return 1;
	}
	printf("USBDEP|ACIK|%s (%s, salt okunur)\n", dev, fs_ok);
	DIR *d = opendir(USB_RO_MNT);
	if (d) {
		struct dirent *de;
		int say = 0;
		while ((de = readdir(d)) != NULL && say < 40) {
			if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
			char yol[320];
			struct stat st;
			snprintf(yol, sizeof(yol), "%s/%s", USB_RO_MNT, de->d_name);
			if (lstat(yol, &st) == 0) {
				printf("DOSYA|%s|%lld|%s\n",
				       S_ISDIR(st.st_mode) ? "D" : "F",
				       (long long)st.st_size, de->d_name);
				say++;
			}
		}
		closedir(d);
	}
	umount2(USB_RO_MNT, MNT_DETACH);
	return 0;
}

static int usb_seri(void)
{
	char dev[64] = "";
	static const char *const on[] = { "/dev/ttyUSB", "/dev/ttyACM" };
	for (int k = 0; k < 2 && !dev[0]; k++) {
		for (int i = 0; i < 4; i++) {
			char p[64];
			snprintf(p, sizeof(p), "%s%d", on[k], i);
			if (access(p, F_OK) == 0) {
				snprintf(dev, sizeof(dev), "%s", p);
				break;
			}
		}
	}
	if (!dev[0]) {
		printf("SERI|YOK|Takili USB-seri aygit yok (/dev/ttyUSB* / /dev/ttyACM*)\n");
		return 0;
	}
	int fd = open(dev, O_RDONLY | O_NOCTTY | O_NONBLOCK);
	if (fd < 0) {
		printf("SERI|HATA|%s acilamadi\n", dev);
		return 1;
	}
	struct termios tio;
	if (tcgetattr(fd, &tio) == 0) {
		cfmakeraw(&tio);
		cfsetispeed(&tio, B115200);
		cfsetospeed(&tio, B115200);
		tcsetattr(fd, TCSANOW, &tio);
	}
	printf("SERI|ACIK|%s (115200 8N1)\n", dev);
	long bitis = mono_ms() + 800L;
	char buf[1024];
	size_t len = 0;
	while (mono_ms() < bitis && len < sizeof(buf) - 1) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		if (poll(&pfd, 1, 150) > 0) {
			ssize_t n = read(fd, buf + len, sizeof(buf) - 1 - len);
			if (n > 0) len += (size_t)n;
			else break;
		}
	}
	close(fd);
	buf[len] = 0;
	if (len == 0) {
		printf("SATIR|(800 ms icinde veri gelmedi)\n");
	} else {
		char *p = buf;
		int s = 0;
		while (*p && s < 20) {
			char *nl = strchr(p, '\n');
			if (nl) *nl = 0;
			for (char *q = p; *q; q++)
				if ((unsigned char)*q < 0x20 || (unsigned char)*q >= 0x7f) *q = ' ';
			if (*p) { printf("SATIR|%s\n", p); s++; }
			if (!nl) break;
			p = nl + 1;
		}
	}
	return 0;
}

/* --- D6: USB aygit taklidi (kk-usb-kip uzerinden) --- */
static int usb_kip_durum(void)
{
	FILE *f = popen("/usr/local/sbin/kk-usb-kip durum 2>/dev/null", "r");
	if (!f) { printf("USBKIP|bilinmiyor\n"); return 1; }
	char b[256] = "";
	if (fgets(b, sizeof(b), f)) {
		b[strcspn(b, "\r\n")] = 0;
		printf("USBKIP|%s\n", b);
	} else {
		printf("USBKIP|bilinmiyor\n");
	}
	pclose(f);
	return 0;
}

static int usb_kip_sec(const char *kip)
{
	if (!kip) return 2;
	if (!strcmp(kip, "ag")) {
		const char *av[] = { "/usr/local/sbin/kk-usb-kip", "ag", NULL };
		int r = calistir_komut(av);
		printf("SONUC|%s|USB kipi: Ethernet (NCM)\n", r == 0 ? "TAMAM" : "HATA");
		return r == 0 ? 0 : 1;
	}
	if (!strcmp(kip, "hid") || !strcmp(kip, "acm")) {
		const char *av[] = { "/usr/local/sbin/kk-usb-kip", "hid", NULL };
		int r = calistir_komut(av);
		printf("SONUC|%s|USB kipi: HID+ACM (Ana Makine koruması etkin)\n", r == 0 ? "TAMAM" : "ENGEL/HATA");
		return r == 0 ? 0 : 1;
	}
	printf("SONUC|BILGI|Depolama (MSC) icin USB Onyukleme sayfasindan imaj secin\n");
	return 0;
}

/* --- Birim sinamasi (--dene) --- */
static int dene(void)
{
	int ok = 0, hata = 0;
#define K(c, ad) do { if (c) ok++; else { hata++; fprintf(stderr, "HATA: %s\n", ad); } } while (0)
	K(guvenli_dosya_ad("01-test.txt") == 1, "gecerli txt adi");
	K(guvenli_dosya_ad("../etc/passwd") == 0, "path traversal engeli");
	K(guvenli_dosya_ad("a/b.txt") == 0, "slash engeli");
	K(guvenli_dosya_ad("foo.sh") == 0, "uzanti kontrolu");
	K(mac_benzeri_mi("AA:BB:CC:DD:EE:FF") == 1, "MAC tespiti");
	K(mac_benzeri_mi("Kulaklik-1") == 0, "normal ad");
	int ms = 0;
	K(ducky_satir_uygula("REM aciklama", 0, 1, &ms) == 0, "ducky REM");
	K(ducky_satir_uygula("DELAY 500", 0, 1, &ms) == 0 && ms == 500, "ducky DELAY");
	K(ducky_satir_uygula("GUI r", 0, 1, &ms) == 0, "ducky GUI");
	K(ducky_satir_uygula("STRING merhaba", 0, 1, &ms) == 0, "ducky STRING");
	K(ducky_satir_uygula("ALT SYSRQ b", 0, 1, &ms) < 0, "SysRq yasagi");
	K(kendi_makine_adi("HOST1") && kendi_makine_adi("NODE-2") && !kendi_makine_adi("bad/name"), "beyaz liste makine");
	K(freq_to_kanal(2452) == 9 && freq_to_kanal(5180) == 36, "frekans->kanal");
	K(!strcmp(guv_sinif("[WPA2-PSK-CCMP][ESS]"), "WPA2"), "guvenlik WPA2");
	K(!strcmp(guv_sinif("[WPA2-PSK+SAE][ESS]"), "WPA3"), "guvenlik WPA3");
	int tk[15] = { 0 }; tk[1] = 3; tk[6] = 0; tk[11] = 2;
	K(en_bos_kanal_24(tk) == 6, "en bos 2.4 GHz kanal");
	K(tailscale_ip_mi("100.64.0.10") == 1 && tailscale_ip_mi("198.51.100.50") == 0, "Tailscale IP tespiti");
	K(!strcmp(oui_uretici("4c:cc:6a:11:22:33"), "Masaustu-PC"), "OUI Masaustu");
	K(!strcmp(ble_uretici_ad(0x004C), "Apple"), "BLE Apple uretici");
	K(!strcmp(ble_tur_tahmin("audio-headset", "", 0), "Kulaklık"), "BLE kulaklik turu");
	{
		char ks[5];
		ble_kisa_uret("AA:BB:CC:DD:EE:FF", ks);
		K(!strcmp(ks, "EEFF"), "BLE 4-hex kisa kimlik (MAC yok)");
	}
	printf("DENE: %d/%d gecti\n", ok, ok + hata);
	return hata ? 1 : 0;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 2) {
		fprintf(stderr, "kullanim: kk-arac hid-liste|hid-oku <ad>|hid-calistir <ad> <usb|uibc>|wifi-kesif [--pasif]|wifi-bul <ssid>|ble-tara|ble-bul <id>|ble-ad-ver <id> <ad>|ag-kontrol|ag-cihazlar|ag-cihaz-detay <ip>|ag-wol <ip>|ag-internet|ag-hiz|ag-yakala [wlan0|usb0]|usb-depolama|usb-seri|usb-kip-durum|usb-kip <ag|hid|msc>|nfc-durum|--dene\n");
		return 2;
	}
	if (!strcmp(argv[1], "--dene")) return dene();
	if (!strcmp(argv[1], "hid-liste")) return hid_liste();
	if (!strcmp(argv[1], "hid-oku") && argc >= 3) return hid_oku(argv[2]);
	if (!strcmp(argv[1], "hid-calistir") && argc >= 4) return hid_calistir(argv[2], argv[3]);
	if (!strcmp(argv[1], "wifi-kesif")) return wifi_kesif(argc >= 3 && !strcmp(argv[2], "--pasif"));
	if (!strcmp(argv[1], "wifi-bul") && argc >= 3) return wifi_bul(argv[2]);
	if (!strcmp(argv[1], "ble-tara")) return ble_tara();
	if (!strcmp(argv[1], "ble-bul") && argc >= 3) return ble_tara_ic(argv[2]);
	if (!strcmp(argv[1], "ble-ad-ver") && argc >= 4) return ble_ad_ver(argv[2], argv[3]);
	if (!strcmp(argv[1], "ag-kontrol")) return ag_kontrol();
	if (!strcmp(argv[1], "ag-cihazlar")) return ag_cihazlar();
	if (!strcmp(argv[1], "ag-cihaz-detay") && argc >= 3) return ag_cihaz_detay(argv[2]);
	if (!strcmp(argv[1], "ag-wol") && argc >= 3) return ag_wol(argv[2]);
	if (!strcmp(argv[1], "ag-internet")) return ag_internet();
	if (!strcmp(argv[1], "ag-hiz")) return ag_hiz();
	if (!strcmp(argv[1], "ag-guvenilir")) return guvenilir_ag_yonet("durum");
	if (!strcmp(argv[1], "guvenilir-ag")) return guvenilir_ag_yonet(argc >= 3 ? argv[2] : "durum");
	if (!strcmp(argv[1], "ag-yakala")) return ag_yakala(argc >= 3 ? argv[2] : "wlan0");
	if (!strcmp(argv[1], "usb-depolama")) return usb_depolama();
	if (!strcmp(argv[1], "usb-seri")) return usb_seri();
	if (!strcmp(argv[1], "usb-kip-durum")) return usb_kip_durum();
	if (!strcmp(argv[1], "usb-kip") && argc >= 3) return usb_kip_sec(argv[2]);
	if (!strcmp(argv[1], "nfc-durum")) {
		FILE *nf = popen("/usr/local/sbin/kk-nfc durum 2>/dev/null", "r");
		char nb[256] = "";
		if (nf) {
			if (fgets(nb, sizeof(nb), nf)) {
				nb[strcspn(nb, "\r\n")] = 0;
				printf("%s\n", nb);
				pclose(nf);
				return 0;
			}
			pclose(nf);
		}
		printf("NFC_DURUM|KAPALI|etiket=0|besleme=kesik|surucu_bekleniyor\n");
		return 0;
	}
	return 2;
}
