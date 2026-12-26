/*
 * Kara Kutu G165-D: Flipper Arac Seti arka uc ikilisi (/usr/local/sbin/kk-arac)
 * Kapsam: yalniz kullanicinin kendi cihazlari, kendi makineleri ve kendi agi.
 * Guvenlik kurallari:
 *  - D1: DuckyScript alt kumesi; /run/kk-hid/gonderim-acik=1 olmadan calismaz; SysRq YASAK.
 *  - D2: Yalniz pasif/gosterim Wi-Fi kesif (deauth/enjeksiyon/monitor YOK; BSSID/MAC YOK).
 *  - D3: Yalniz BLE ad + RSSI gosterim (MAC adresi ASLA basilmaz).
 *  - D4: Port kontrolu YALNIZ /etc/kk-pc.conf icindeki yerel makineler ve Kara Kutu;
 *        paket yakalama YALNIZ cihazin kendi wlan0/usb0 arayuzunde (MAC/payload yok).
 *  - D5: USB depolama YALNIZ salt okunur (MS_RDONLY|MS_NOEXEC|MS_NOSUID|MS_NODEV) + aninda umount;
 *        USB-seri YALNIZ /dev/ttyUSB* veya /dev/ttyACM* 115200 8N1.
 *  - D6: Mevcut /usr/local/sbin/kk-usb-kip uzerinden gadget secimi (ana makine korumasi aynen).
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
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

/* --- D2: Wi-Fi kesif panosu (yalniz pasif/gosterim; BSSID/MAC YOK) --- */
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
};

static int wifi_kesif(int pasif)
{
	/* Win+K calisiyorsa kesinlikle tarama tetikleme */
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
	FILE *f = popen("/usr/sbin/wpa_cli -p /run/kk-wifi -i wlan0 scan_results 2>/dev/null", "r");
	if (!f) return 1;

	struct wifi_satir ag[32];
	int n = 0;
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
		const char *ham_ad = t4 + 1;
		const char *goster_ad = (*ham_ad) ? ham_ad : "(Gizli ag)";

		int idx = -1;
		for (int i = 0; i < n; i++) {
			if (strcmp(ag[i].ssid, goster_ad) == 0 && ag[i].bant == (freq >= 4900 ? 5 : 2)) {
				idx = i;
				break;
			}
		}
		if (idx >= 0) {
			if (rssi > ag[idx].rssi) {
				ag[idx].rssi = rssi;
				ag[idx].kanal = freq_to_kanal(freq);
			}
		} else if (n < 32) {
			snprintf(ag[n].ssid, sizeof(ag[n].ssid), "%s", goster_ad);
			for (char *p = ag[n].ssid; *p; p++) if (*p == '|') *p = ' ';
			ag[n].kanal = freq_to_kanal(freq);
			ag[n].bant = (freq >= 4900) ? 5 : 2;
			ag[n].rssi = rssi;
			snprintf(ag[n].guv, sizeof(ag[n].guv), "%s", guv_sinif(flags));
			n++;
		}
	}
	pclose(f);

	for (int i = 0; i < n; i++)
		for (int j = i + 1; j < n; j++)
			if (ag[j].rssi > ag[i].rssi) {
				struct wifi_satir tmp = ag[i];
				ag[i] = ag[j];
				ag[j] = tmp;
			}

	for (int i = 0; i < n && i < 24; i++)
		printf("WIFI|%s|%d|%s|%d|%s\n",
		       ag[i].ssid, ag[i].kanal,
		       ag[i].bant == 5 ? "5 GHz" : "2,4 GHz",
		       ag[i].rssi, ag[i].guv);
	return 0;
}

/* --- D3: BLE tarayici (yalniz ad + RSSI; MAC ASLA basilmaz!) --- */
static int ble_tara(void)
{
	if (access("/sys/class/bluetooth/hci0", F_OK) != 0) {
		printf("BLE_DURUM|KAPALI|Bluetooth kapali (Ayarlar > Bluetooth'tan acin)\n");
		return 0;
	}
	/* Kisa 4 sn BLE tarama (bluetoothctl) */
	int r = system("timeout 5 bluetoothctl --timeout 4 scan le >/dev/null 2>&1");
	(void)r;
	FILE *f = popen("bluetoothctl devices 2>/dev/null", "r");
	if (!f) return 1;

	char satir[256];
	int say = 0;
	while (fgets(satir, sizeof(satir), f) && say < 24) {
		char mac[32] = "", ad[128] = "";
		if (sscanf(satir, "Device %31s %127[^\r\n]", mac, ad) < 1) continue;
		if (strlen(mac) != 17) continue;

		char cmd[96], b[256];
		int rssi = -127;
		snprintf(cmd, sizeof(cmd), "bluetoothctl info %s 2>/dev/null", mac);
		FILE *fi = popen(cmd, "r");
		if (fi) {
			while (fgets(b, sizeof(b), fi)) {
				char *p = strstr(b, "RSSI:");
				if (p) {
					char *par = strchr(p, '(');
					if (par) rssi = atoi(par + 1);
					else rssi = (int)strtol(p + 5, NULL, 0);
				}
			}
			pclose(fi);
		}
		if (!ad[0] || mac_benzeri_mi(ad))
			snprintf(ad, sizeof(ad), "Adsiz BLE cihaz");
		for (char *p = ad; *p; p++) if (*p == '|') *p = ' ';
		if (rssi > -127)
			printf("BLE|%s|%d dBm\n", ad, rssi);
		else
			printf("BLE|%s|--\n", ad);
		say++;
	}
	pclose(f);
	if (say == 0)
		printf("BLE_DURUM|BOS|Cevrede BLE cihazi bulunamadi\n");
	return 0;
}

/* --- D4: Ag arac seti (yalniz kendi makinelerimiz + kendi arayuzumuz) --- */
static int tcp_port_acik(const char *ip, int port, int timeout_ms)
{
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
	if (fd < 0) return 0;
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) { close(fd); return 0; }
	int r = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
	if (r == 0) { close(fd); return 1; }
	if (errno != EINPROGRESS) { close(fd); return 0; }
	struct pollfd pfd = { .fd = fd, .events = POLLOUT };
	int pr = poll(&pfd, 1, timeout_ms);
	int ok = 0;
	if (pr > 0) {
		int err = 0;
		socklen_t el = sizeof(err);
		if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && err == 0)
			ok = 1;
	}
	close(fd);
	return ok;
}

static int yerel_ip_mi(const char *ip)
{
	struct in_addr ia;
	uint32_t a;
	if (!ip || inet_pton(AF_INET, ip, &ia) != 1) return 0;
	a = ntohl(ia.s_addr);
	if ((a & 0xFF000000u) == 0x7F000000u) return 1;	/* loopback /8 */
	if ((a & 0xFF000000u) == 0x0A000000u) return 1;	/* RFC1918 class A */
	if ((a & 0xFFF00000u) == 0xAC100000u) return 1;	/* RFC1918 class B */
	if ((a & 0xFFFF0000u) == 0xC0A80000u) return 1;	/* RFC1918 class C */
	if ((a & 0xFFC00000u) == 0x64400000u) return 1;	/* RFC6598 CGNAT */
	return 0;
}

static int kendi_makine_gecerli(const char *ad, const char *ip)
{
	size_t n = ad ? strlen(ad) : 0;
	if (n < 1 || n > 20) return 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)ad[i];
		if (!(isalnum(c) || c == '-' || c == '_')) return 0;
	}
	return yerel_ip_mi(ip);
}

static int ag_kontrol(void)
{
	struct { char ad[24]; char ip[32]; int portlar[5]; int pn; } hedef[8];
	int hn = 0;

	/* Sabit kendi hedeflerimiz */
	snprintf(hedef[hn].ad, sizeof(hedef[0].ad), "Kara Kutu");
	snprintf(hedef[hn].ip, sizeof(hedef[0].ip), "127.0.0.1");
	hedef[hn].portlar[0] = 2222; hedef[hn].portlar[1] = 7236; hedef[hn].pn = 2; hn++;

	snprintf(hedef[hn].ad, sizeof(hedef[0].ad), "Ana Makine (USB)");
	snprintf(hedef[hn].ip, sizeof(hedef[0].ip), "172.16.42.2");
	hedef[hn].portlar[0] = 22; hedef[hn].portlar[1] = 8600; hedef[hn].pn = 2; hn++;

	/* /etc/kk-pc.conf (yalniz yerel/ozel IP araligindaki yapilandirilmis makineler) */
	FILE *f = fopen(env_or("KK_PC_CONF", PC_CONF_DEFAULT), "r");
	if (f) {
		char s[256];
		while (fgets(s, sizeof(s), f) && hn < 8) {
			s[strcspn(s, "\r\n")] = 0;
			if (!s[0] || s[0] == '#') continue;
			char *eq = strchr(s, '=');
			if (!eq) continue;
			*eq = 0;
			const char *u = eq + 1;
			if (strncmp(u, "http://", 7) == 0) u += 7;
			else if (strncmp(u, "https://", 8) == 0) u += 8;
			char ip[32] = "";
			int k = 0;
			while (u[k] && u[k] != ':' && u[k] != '/' && k < 31) {
				ip[k] = u[k];
				k++;
			}
			ip[k] = 0;
			if (!kendi_makine_gecerli(s, ip)) continue;
			snprintf(hedef[hn].ad, sizeof(hedef[0].ad), "%.20s", s);
			snprintf(hedef[hn].ip, sizeof(hedef[0].ip), "%s", ip);
			hedef[hn].portlar[0] = 22;
			hedef[hn].portlar[1] = 8600;
			hedef[hn].portlar[2] = 3389;
			hedef[hn].portlar[3] = 445;
			hedef[hn].pn = 4;
			hn++;
		}
		fclose(f);
	}

	for (int i = 0; i < hn; i++) {
		char acik[96] = "";
		for (int j = 0; j < hedef[i].pn; j++) {
			if (tcp_port_acik(hedef[i].ip, hedef[i].portlar[j], 300)) {
				char pb[16];
				snprintf(pb, sizeof(pb), "%s%d", acik[0] ? "," : "", hedef[i].portlar[j]);
				strncat(acik, pb, sizeof(acik) - strlen(acik) - 1);
			}
		}
		printf("AG|%s|%s|%s\n", hedef[i].ad, hedef[i].ip, acik[0] ? acik : "kapali/erisilemez");
	}
	return 0;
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
		printf("SONUC|%s|USB kipi: HID+ACM (ana makinede engellenir)\n", r == 0 ? "TAMAM" : "ENGEL/HATA");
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
	K(kendi_makine_gecerli("HOST1", "172.16.42.2") && kendi_makine_gecerli("NODE_2", "127.0.0.1") && !kendi_makine_gecerli("DIS", "8.8.8.8"), "beyaz liste yerel makine");
	K(freq_to_kanal(2452) == 9 && freq_to_kanal(5180) == 36, "frekans->kanal");
	K(!strcmp(guv_sinif("[WPA2-PSK-CCMP][ESS]"), "WPA2"), "guvenlik WPA2");
	K(!strcmp(guv_sinif("[WPA2-PSK+SAE][ESS]"), "WPA3"), "guvenlik WPA3");
	printf("DENE: %d/%d gecti\n", ok, ok + hata);
	return hata ? 1 : 0;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "kullanim: kk-arac hid-liste|hid-oku <ad>|hid-calistir <ad> <usb|uibc>|wifi-kesif [--pasif]|ble-tara|ag-kontrol|ag-yakala [wlan0|usb0]|usb-depolama|usb-seri|usb-kip-durum|usb-kip <ag|hid|msc>|nfc-durum|--dene\n");
		return 2;
	}
	if (!strcmp(argv[1], "--dene")) return dene();
	if (!strcmp(argv[1], "hid-liste")) return hid_liste();
	if (!strcmp(argv[1], "hid-oku") && argc >= 3) return hid_oku(argv[2]);
	if (!strcmp(argv[1], "hid-calistir") && argc >= 4) return hid_calistir(argv[2], argv[3]);
	if (!strcmp(argv[1], "wifi-kesif")) return wifi_kesif(argc >= 3 && !strcmp(argv[2], "--pasif"));
	if (!strcmp(argv[1], "ble-tara")) return ble_tara();
	if (!strcmp(argv[1], "ag-kontrol")) return ag_kontrol();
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
