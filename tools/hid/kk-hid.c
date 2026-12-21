// SPDX-License-Identifier: GPL-2.0
/*
 * kk-hid: USB HID gonderim araci (G131, asama 1).
 *
 *  - Guvenlik: varsayilan KAPALI. Gonderim yalniz KK_HID_ANAHTAR (/run/kk-hid/gonderim-acik)
 *    dosyasi "1" iceriyorsa yapilir; aksi halde hicbir /dev/hidg* acilmaz (cikis 77).
 *  - Asama 1 kapsaminda SysRq (0x46) yasaktir.
 *  - Aygitlar:
 *      KK_HID_KLAVYE (/dev/hidg0): 8 B boot klavye raporu
 *      KK_HID_FARE   (/dev/hidg1): 4 B goreli fare + tekerlek raporu
 *      KK_HID_MEDYA  (/dev/hidg2): 2 B tuketici (medya/ses) raporu
 *
 * Kullanim:
 *   kk-hid durum
 *   kk-hid dogrula <makro-dizisi>
 *   kk-hid tus <ifade>                         (or. Win+L, Ctrl+Alt+T, Enter)
 *   kk-hid yaz [--duzen us|trq] <metin>        (UTF-8 metin)
 *   kk-hid fare <dx> <dy> [dugme] [teker]      (dugme: yok|sol|sag|orta|tik|sag-tik|orta-tik|cift-tik|0..7)
 *   kk-hid medya <ad>                          (ses+|ses-|sessiz|oynat|sonraki|onceki|dur|parlak+|parlak-)
 *   kk-hid makro <dizi>                        (';'-ayrik: tus/yaz/fare/medya/bekle)
 *   kk-hid --dene                              (yerlesik birim sinamalari)
 */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_YAZ_KAR 256
#define MAX_MAKRO_ADIM 32
#define MAX_BEKLE_MS 5000
#define YAZMA_ZAMAN_MS 500
#define SYSRQ_KOD 0x46

static const char *yol_al(const char *env, const char *vars)
{
	const char *v = getenv(env);
	return (v && *v) ? v : vars;
}

static int gecikme_ms(void)
{
	const char *v = getenv("KK_HID_GECIKME_MS");
	int n;

	if (!v || !*v)
		return 20;
	n = atoi(v);
	if (n < 0) n = 0;
	if (n > 200) n = 200;
	return n;
}

static void uyu_ms(int ms)
{
	struct timespec ts;

	if (ms <= 0)
		return;
	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (long)(ms % 1000) * 1000000L;
	while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
		;
}

static int kucuk_esit(const char *a, const char *b)
{
	while (*a && *b) {
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
			return 0;
		a++;
		b++;
	}
	return *a == 0 && *b == 0;
}

/* guvenli tamsayi ayristirici (GLIBC <= 2.36; __isoc23_strtol kullanmaz) */
static int sayi_oku(const char *s, int *out)
{
	long v = 0;
	int neg = 0, var = 0;

	if (!s || !*s)
		return -1;
	if (*s == '-') {
		neg = 1;
		s++;
	} else if (*s == '+') {
		s++;
	}
	if (!*s)
		return -1;
	while (*s) {
		if (*s < '0' || *s > '9')
			return -1;
		v = v * 10 + (*s - '0');
		if (v > 1000000L)
			return -1;
		var = 1;
		s++;
	}
	if (!var)
		return -1;
	*out = (int)(neg ? -v : v);
	return 0;
}

static int hex_oku(const char *s, unsigned *out)
{
	unsigned v = 0;
	int n = 0;

	if (!s || s[0] != '0' || (s[1] != 'x' && s[1] != 'X') || !s[2])
		return -1;
	s += 2;
	while (*s) {
		unsigned d;

		if (*s >= '0' && *s <= '9') d = (unsigned)(*s - '0');
		else if (*s >= 'a' && *s <= 'f') d = (unsigned)(*s - 'a' + 10);
		else if (*s >= 'A' && *s <= 'F') d = (unsigned)(*s - 'A' + 10);
		else return -1;
		v = (v << 4) | d;
		if (++n > 4)
			return -1;
		s++;
	}
	*out = v;
	return 0;
}

/* ---------------------------------------------------------------- guvenlik kapisi */
static int gonderim_acik_mi(void)
{
	const char *p = yol_al("KK_HID_ANAHTAR", "/run/kk-hid/gonderim-acik");
	char b[16];
	int fd = open(p, O_RDONLY | O_CLOEXEC);
	ssize_t r;

	if (fd < 0)
		return 0;
	r = read(fd, b, sizeof(b) - 1);
	close(fd);
	if (r <= 0)
		return 0;
	b[r] = 0;
	while (r > 0 && (b[r - 1] == '\n' || b[r - 1] == '\r' || b[r - 1] == ' ' || b[r - 1] == '\t'))
		b[--r] = 0;
	return strcmp(b, "1") == 0;
}

static int rapor_yaz(const char *yol, const uint8_t *veri, size_t boy)
{
	int fd = open(yol, O_WRONLY | O_NONBLOCK | O_APPEND | O_CLOEXEC);
	size_t off = 0;

	if (fd < 0) {
		fprintf(stderr, "kk-hid: HATA: %s acilamadi: %s\n", yol, strerror(errno));
		return -1;
	}
	while (off < boy) {
		struct pollfd pf = { .fd = fd, .events = POLLOUT };
		int pr = poll(&pf, 1, YAZMA_ZAMAN_MS);
		ssize_t w;

		if (pr == 0) {
			fprintf(stderr, "kk-hid: HATA: %s yazma zaman asimi (host dinlemiyor?)\n", yol);
			close(fd);
			return -1;
		}
		if (pr < 0) {
			if (errno == EINTR)
				continue;
			fprintf(stderr, "kk-hid: HATA: %s poll: %s\n", yol, strerror(errno));
			close(fd);
			return -1;
		}
		w = write(fd, veri + off, boy - off);
		if (w < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			fprintf(stderr, "kk-hid: HATA: %s yazma: %s\n", yol, strerror(errno));
			close(fd);
			return -1;
		}
		off += (size_t)w;
	}
	close(fd);
	return 0;
}

/* ---------------------------------------------------------------- klavye tablosu */
struct tus_es { const char *ad; uint8_t kod; };

static const struct tus_es k_tuslar[] = {
	{ "a", 0x04 }, { "b", 0x05 }, { "c", 0x06 }, { "d", 0x07 }, { "e", 0x08 },
	{ "f", 0x09 }, { "g", 0x0a }, { "h", 0x0b }, { "i", 0x0c }, { "j", 0x0d },
	{ "k", 0x0e }, { "l", 0x0f }, { "m", 0x10 }, { "n", 0x11 }, { "o", 0x12 },
	{ "p", 0x13 }, { "q", 0x14 }, { "r", 0x15 }, { "s", 0x16 }, { "t", 0x17 },
	{ "u", 0x18 }, { "v", 0x19 }, { "w", 0x1a }, { "x", 0x1b }, { "y", 0x1c },
	{ "z", 0x1d },
	{ "1", 0x1e }, { "2", 0x1f }, { "3", 0x20 }, { "4", 0x21 }, { "5", 0x22 },
	{ "6", 0x23 }, { "7", 0x24 }, { "8", 0x25 }, { "9", 0x26 }, { "0", 0x27 },
	{ "enter", 0x28 }, { "return", 0x28 },
	{ "esc", 0x29 }, { "escape", 0x29 },
	{ "backspace", 0x2a }, { "bs", 0x2a },
	{ "tab", 0x2b },
	{ "space", 0x2c }, { "bosluk", 0x2c },
	{ "minus", 0x2d }, { "-", 0x2d },
	{ "equal", 0x2e }, { "=", 0x2e },
	{ "lbracket", 0x2f }, { "[", 0x2f },
	{ "rbracket", 0x30 }, { "]", 0x30 },
	{ "backslash", 0x31 }, { "\\", 0x31 },
	{ "semicolon", 0x33 }, { ";", 0x33 },
	{ "apostrophe", 0x34 }, { "'", 0x34 },
	{ "grave", 0x35 }, { "`", 0x35 },
	{ "comma", 0x36 }, { ",", 0x36 },
	{ "dot", 0x37 }, { ".", 0x37 },
	{ "slash", 0x38 }, { "/", 0x38 },
	{ "capslock", 0x39 },
	{ "f1", 0x3a }, { "f2", 0x3b }, { "f3", 0x3c }, { "f4", 0x3d },
	{ "f5", 0x3e }, { "f6", 0x3f }, { "f7", 0x40 }, { "f8", 0x41 },
	{ "f9", 0x42 }, { "f10", 0x43 }, { "f11", 0x44 }, { "f12", 0x45 },
	/* 0x46 (PrintScreen/SysRq) asama 1'de bilerek YOK */
	{ "scrolllock", 0x47 }, { "pause", 0x48 },
	{ "insert", 0x49 }, { "ins", 0x49 },
	{ "home", 0x4a },
	{ "pageup", 0x4b }, { "pgup", 0x4b },
	{ "delete", 0x4c }, { "del", 0x4c },
	{ "end", 0x4d },
	{ "pagedown", 0x4e }, { "pgdn", 0x4e },
	{ "right", 0x4f }, { "sag", 0x4f },
	{ "left", 0x50 }, { "sol", 0x50 },
	{ "down", 0x51 }, { "asagi", 0x51 },
	{ "up", 0x52 }, { "yukari", 0x52 },
	{ "menu", 0x65 }, { "app", 0x65 },
};

static uint8_t mod_bul(const char *s)
{
	if (kucuk_esit(s, "ctrl") || kucuk_esit(s, "lctrl")) return 0x01;
	if (kucuk_esit(s, "shift") || kucuk_esit(s, "lshift")) return 0x02;
	if (kucuk_esit(s, "alt") || kucuk_esit(s, "lalt")) return 0x04;
	if (kucuk_esit(s, "win") || kucuk_esit(s, "gui") || kucuk_esit(s, "lgui") ||
	    kucuk_esit(s, "super") || kucuk_esit(s, "meta")) return 0x08;
	if (kucuk_esit(s, "rctrl")) return 0x10;
	if (kucuk_esit(s, "rshift")) return 0x20;
	if (kucuk_esit(s, "ralt") || kucuk_esit(s, "altgr")) return 0x40;
	if (kucuk_esit(s, "rgui") || kucuk_esit(s, "rwin")) return 0x80;
	return 0;
}

static int tus_kod_bul(const char *s, uint8_t *kod)
{
	size_t i;
	unsigned hx;

	if (kucuk_esit(s, "sysrq") || kucuk_esit(s, "printscreen") || kucuk_esit(s, "prtsc"))
		return -1;
	if (hex_oku(s, &hx) == 0) {
		if (hx < 0x04 || hx > 0x65 || hx == SYSRQ_KOD)
			return -1;
		*kod = (uint8_t)hx;
		return 0;
	}
	for (i = 0; i < sizeof(k_tuslar) / sizeof(k_tuslar[0]); i++) {
		if (kucuk_esit(s, k_tuslar[i].ad)) {
			*kod = k_tuslar[i].kod;
			return 0;
		}
	}
	return -1;
}

static int tus_ifade_coz(const char *ifade, uint8_t rapor[8])
{
	char b[128];
	char *p, *son;
	int nk = 0;

	if (!ifade || !*ifade || strlen(ifade) >= sizeof(b))
		return -1;
	strcpy(b, ifade);
	memset(rapor, 0, 8);
	p = b;
	while (*p) {
		uint8_t m, k;

		son = strchr(p, '+');
		if (son)
			*son = 0;
		if (!*p)
			return -1;
		m = mod_bul(p);
		if (m) {
			rapor[0] |= m;
		} else if (tus_kod_bul(p, &k) == 0) {
			if (nk >= 6)
				return -1;
			rapor[2 + nk++] = k;
		} else {
			return -1;
		}
		if (!son)
			break;
		p = son + 1;
	}
	if (rapor[0] == 0 && nk == 0)
		return -1;
	return 0;
}

static int klavye_rapor_gonder(const uint8_t rapor[8])
{
	const char *dev = yol_al("KK_HID_KLAVYE", "/dev/hidg0");
	uint8_t bos[8] = { 0 };
	int g = gecikme_ms();

	if (rapor_yaz(dev, rapor, 8) < 0)
		return -1;
	uyu_ms(g);
	if (rapor_yaz(dev, bos, 8) < 0)
		return -1;
	uyu_ms(g);
	return 0;
}

/* ---------------------------------------------------------------- UTF-8 -> HID (US / TRQ) */
static int utf8_al(const char **sp, uint32_t *cp)
{
	const unsigned char *s = (const unsigned char *)*sp;

	if (!*s)
		return 0;
	if (s[0] < 0x80) {
		*cp = s[0];
		*sp += 1;
		return 1;
	}
	if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
		*cp = ((uint32_t)(s[0] & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
		*sp += 2;
		return 1;
	}
	if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
		*cp = ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (uint32_t)(s[2] & 0x3F);
		*sp += 3;
		return 1;
	}
	return -1;
}

static int kar_us(uint32_t c, uint8_t *mod, uint8_t *kod)
{
	*mod = 0;
	if (c >= 'a' && c <= 'z') { *kod = (uint8_t)(0x04 + (c - 'a')); return 0; }
	if (c >= 'A' && c <= 'Z') { *mod = 0x02; *kod = (uint8_t)(0x04 + (c - 'A')); return 0; }
	if (c >= '1' && c <= '9') { *kod = (uint8_t)(0x1e + (c - '1')); return 0; }
	if (c == '0') { *kod = 0x27; return 0; }
	switch (c) {
	case '\n': *kod = 0x28; return 0;
	case '\t': *kod = 0x2b; return 0;
	case ' ':  *kod = 0x2c; return 0;
	case '-':  *kod = 0x2d; return 0;
	case '_':  *mod = 0x02; *kod = 0x2d; return 0;
	case '=':  *kod = 0x2e; return 0;
	case '+':  *mod = 0x02; *kod = 0x2e; return 0;
	case '[':  *kod = 0x2f; return 0;
	case '{':  *mod = 0x02; *kod = 0x2f; return 0;
	case ']':  *kod = 0x30; return 0;
	case '}':  *mod = 0x02; *kod = 0x30; return 0;
	case '\\': *kod = 0x31; return 0;
	case '|':  *mod = 0x02; *kod = 0x31; return 0;
	case ';':  *kod = 0x33; return 0;
	case ':':  *mod = 0x02; *kod = 0x33; return 0;
	case '\'': *kod = 0x34; return 0;
	case '"':  *mod = 0x02; *kod = 0x34; return 0;
	case '`':  *kod = 0x35; return 0;
	case '~':  *mod = 0x02; *kod = 0x35; return 0;
	case ',':  *kod = 0x36; return 0;
	case '<':  *mod = 0x02; *kod = 0x36; return 0;
	case '.':  *kod = 0x37; return 0;
	case '>':  *mod = 0x02; *kod = 0x37; return 0;
	case '/':  *kod = 0x38; return 0;
	case '?':  *mod = 0x02; *kod = 0x38; return 0;
	case '!':  *mod = 0x02; *kod = 0x1e; return 0;
	case '@':  *mod = 0x02; *kod = 0x1f; return 0;
	case '#':  *mod = 0x02; *kod = 0x20; return 0;
	case '$':  *mod = 0x02; *kod = 0x21; return 0;
	case '%':  *mod = 0x02; *kod = 0x22; return 0;
	case '^':  *mod = 0x02; *kod = 0x23; return 0;
	case '&':  *mod = 0x02; *kod = 0x24; return 0;
	case '*':  *mod = 0x02; *kod = 0x25; return 0;
	case '(':  *mod = 0x02; *kod = 0x26; return 0;
	case ')':  *mod = 0x02; *kod = 0x27; return 0;
	default: return -1;
	}
}

static int kar_trq(uint32_t c, uint8_t *mod, uint8_t *kod)
{
	*mod = 0;
	/* TR-Q: I/i harfleri US'den farkli: 0x0C = ı/I, 0x34 = i/İ */
	if (c == 'i')    { *kod = 0x34; return 0; }
	if (c == 0x0130) { *mod = 0x02; *kod = 0x34; return 0; } /* İ */
	if (c == 0x0131) { *kod = 0x0c; return 0; }              /* ı */
	if (c == 'I')    { *mod = 0x02; *kod = 0x0c; return 0; }
	if (c >= 'a' && c <= 'z') { *kod = (uint8_t)(0x04 + (c - 'a')); return 0; }
	if (c >= 'A' && c <= 'Z') { *mod = 0x02; *kod = (uint8_t)(0x04 + (c - 'A')); return 0; }
	if (c >= '1' && c <= '9') { *kod = (uint8_t)(0x1e + (c - '1')); return 0; }
	if (c == '0') { *kod = 0x27; return 0; }
	switch (c) {
	case '\n':   *kod = 0x28; return 0;
	case '\t':   *kod = 0x2b; return 0;
	case ' ':    *kod = 0x2c; return 0;
	case 0x011f: *kod = 0x2f; return 0;              /* ğ */
	case 0x011e: *mod = 0x02; *kod = 0x2f; return 0; /* Ğ */
	case 0x00fc: *kod = 0x30; return 0;              /* ü */
	case 0x00dc: *mod = 0x02; *kod = 0x30; return 0; /* Ü */
	case 0x015f: *kod = 0x33; return 0;              /* ş */
	case 0x015e: *mod = 0x02; *kod = 0x33; return 0; /* Ş */
	case 0x00f6: *kod = 0x36; return 0;              /* ö */
	case 0x00d6: *mod = 0x02; *kod = 0x36; return 0; /* Ö */
	case 0x00e7: *kod = 0x37; return 0;              /* ç */
	case 0x00c7: *mod = 0x02; *kod = 0x37; return 0; /* Ç */
	case '.':    *kod = 0x38; return 0;
	case ':':    *mod = 0x02; *kod = 0x38; return 0;
	case ',':    *kod = 0x31; return 0;
	case ';':    *mod = 0x02; *kod = 0x31; return 0;
	case '*':    *kod = 0x2d; return 0;
	case '?':    *mod = 0x02; *kod = 0x2d; return 0;
	case '-':    *kod = 0x2e; return 0;
	case '_':    *mod = 0x02; *kod = 0x2e; return 0;
	case '"':    *kod = 0x35; return 0;
	case '!':    *mod = 0x02; *kod = 0x1e; return 0;
	case '\'':   *mod = 0x02; *kod = 0x1f; return 0;
	case '^':    *mod = 0x02; *kod = 0x20; return 0;
	case '+':    *mod = 0x02; *kod = 0x21; return 0;
	case '%':    *mod = 0x02; *kod = 0x22; return 0;
	case '&':    *mod = 0x02; *kod = 0x23; return 0;
	case '/':    *mod = 0x02; *kod = 0x24; return 0;
	case '(':    *mod = 0x02; *kod = 0x25; return 0;
	case ')':    *mod = 0x02; *kod = 0x26; return 0;
	case '=':    *mod = 0x02; *kod = 0x27; return 0;
	case '<':    *kod = 0x64; return 0;
	case '>':    *mod = 0x02; *kod = 0x64; return 0;
	case '@':    *mod = 0x40; *kod = 0x14; return 0; /* AltGr+q */
	case 0x20ac: *mod = 0x40; *kod = 0x08; return 0; /* € AltGr+e */
	case '#':    *mod = 0x40; *kod = 0x20; return 0; /* AltGr+3 */
	case '$':    *mod = 0x40; *kod = 0x21; return 0; /* AltGr+4 */
	case '{':    *mod = 0x40; *kod = 0x24; return 0; /* AltGr+7 */
	case '[':    *mod = 0x40; *kod = 0x25; return 0; /* AltGr+8 */
	case ']':    *mod = 0x40; *kod = 0x26; return 0; /* AltGr+9 */
	case '}':    *mod = 0x40; *kod = 0x27; return 0; /* AltGr+0 */
	case '\\':   *mod = 0x40; *kod = 0x2d; return 0; /* AltGr+* */
	case '|':    *mod = 0x40; *kod = 0x2e; return 0; /* AltGr+- */
	case '~':    *mod = 0x40; *kod = 0x30; return 0; /* AltGr+ü */
	default: return -1;
	}
}

static int metin_dogrula(const char *metin, int trq)
{
	const char *p = metin;
	uint32_t cp;
	uint8_t m, k;
	int n = 0, r;

	if (!metin || !*metin)
		return -1;
	while ((r = utf8_al(&p, &cp)) > 0) {
		if (++n > MAX_YAZ_KAR)
			return -1;
		if ((trq ? kar_trq(cp, &m, &k) : kar_us(cp, &m, &k)) < 0)
			return -1;
	}
	return r < 0 ? -1 : 0;
}

static int metin_gonder(const char *metin, int trq)
{
	const char *p = metin;
	uint32_t cp;
	uint8_t r[8];

	if (metin_dogrula(metin, trq) < 0)
		return -1;
	while (utf8_al(&p, &cp) > 0) {
		memset(r, 0, sizeof(r));
		if ((trq ? kar_trq(cp, &r[0], &r[2]) : kar_us(cp, &r[0], &r[2])) < 0)
			return -1;
		if (klavye_rapor_gonder(r) < 0)
			return -1;
	}
	return 0;
}

/* ---------------------------------------------------------------- fare (4 B rapor) */
enum {
	FARE_BASILI = 0,
	FARE_SOL_TIK = 1,
	FARE_SAG_TIK = 2,
	FARE_ORTA_TIK = 3,
	FARE_CIFT_TIK = 4,
};

struct fare_is {
	int dx, dy, teker;
	uint8_t dugme;
	int tik_tur;
};

static int fare_dugme_coz(const char *s, uint8_t *dugme, int *tik_tur)
{
	int v;

	*dugme = 0;
	*tik_tur = FARE_BASILI;
	if (!s || !*s || kucuk_esit(s, "yok") || kucuk_esit(s, "0")) return 0;
	if (kucuk_esit(s, "sol") || kucuk_esit(s, "1")) { *dugme = 1; return 0; }
	if (kucuk_esit(s, "sag") || kucuk_esit(s, "2")) { *dugme = 2; return 0; }
	if (kucuk_esit(s, "orta") || kucuk_esit(s, "4")) { *dugme = 4; return 0; }
	if (kucuk_esit(s, "tik") || kucuk_esit(s, "sol-tik")) { *tik_tur = FARE_SOL_TIK; return 0; }
	if (kucuk_esit(s, "sag-tik")) { *tik_tur = FARE_SAG_TIK; return 0; }
	if (kucuk_esit(s, "orta-tik")) { *tik_tur = FARE_ORTA_TIK; return 0; }
	if (kucuk_esit(s, "cift-tik")) { *tik_tur = FARE_CIFT_TIK; return 0; }
	if (sayi_oku(s, &v) == 0 && v >= 0 && v <= 7) { *dugme = (uint8_t)v; return 0; }
	return -1;
}

static int8_t parca127(int *v)
{
	int x = *v;

	if (x > 127) x = 127;
	else if (x < -127) x = -127;
	*v -= x;
	return (int8_t)x;
}

static int fare_tik_yap(const char *dev, uint8_t btn)
{
	uint8_t bas[4] = { btn, 0, 0, 0 };
	uint8_t bir[4] = { 0, 0, 0, 0 };
	int g = gecikme_ms();

	if (rapor_yaz(dev, bas, 4) < 0)
		return -1;
	uyu_ms(g);
	if (rapor_yaz(dev, bir, 4) < 0)
		return -1;
	uyu_ms(g);
	return 0;
}

static int fare_gonder(const struct fare_is *f)
{
	const char *dev = yol_al("KK_HID_FARE", "/dev/hidg1");
	int rx = f->dx, ry = f->dy, rw = f->teker;
	int hareket_var = (rx != 0 || ry != 0 || rw != 0 || f->tik_tur == FARE_BASILI);

	while (hareket_var) {
		uint8_t r[4];

		r[0] = f->dugme;
		r[1] = (uint8_t)parca127(&rx);
		r[2] = (uint8_t)parca127(&ry);
		r[3] = (uint8_t)parca127(&rw);
		if (rapor_yaz(dev, r, 4) < 0)
			return -1;
		hareket_var = (rx != 0 || ry != 0 || rw != 0);
	}
	if (f->tik_tur == FARE_SOL_TIK) return fare_tik_yap(dev, 1);
	if (f->tik_tur == FARE_SAG_TIK) return fare_tik_yap(dev, 2);
	if (f->tik_tur == FARE_ORTA_TIK) return fare_tik_yap(dev, 4);
	if (f->tik_tur == FARE_CIFT_TIK) {
		if (fare_tik_yap(dev, 1) < 0) return -1;
		uyu_ms(gecikme_ms());
		return fare_tik_yap(dev, 1);
	}
	return 0;
}

/* ---------------------------------------------------------------- medya (2 B LE rapor) */
static int medya_kod_bul(const char *s, uint16_t *kod)
{
	if (kucuk_esit(s, "ses+") || kucuk_esit(s, "vol+") || kucuk_esit(s, "volup")) { *kod = 0x00e9; return 0; }
	if (kucuk_esit(s, "ses-") || kucuk_esit(s, "vol-") || kucuk_esit(s, "voldown")) { *kod = 0x00ea; return 0; }
	if (kucuk_esit(s, "sessiz") || kucuk_esit(s, "mute")) { *kod = 0x00e2; return 0; }
	if (kucuk_esit(s, "oynat") || kucuk_esit(s, "duraklat") || kucuk_esit(s, "play") || kucuk_esit(s, "playpause")) { *kod = 0x00cd; return 0; }
	if (kucuk_esit(s, "sonraki") || kucuk_esit(s, "next")) { *kod = 0x00b5; return 0; }
	if (kucuk_esit(s, "onceki") || kucuk_esit(s, "prev")) { *kod = 0x00b6; return 0; }
	if (kucuk_esit(s, "dur") || kucuk_esit(s, "stop")) { *kod = 0x00b7; return 0; }
	if (kucuk_esit(s, "parlak+") || kucuk_esit(s, "bri+")) { *kod = 0x006f; return 0; }
	if (kucuk_esit(s, "parlak-") || kucuk_esit(s, "bri-")) { *kod = 0x0070; return 0; }
	return -1;
}

static int medya_gonder(uint16_t kod)
{
	const char *dev = yol_al("KK_HID_MEDYA", "/dev/hidg2");
	uint8_t r[2] = { (uint8_t)(kod & 0xff), (uint8_t)((kod >> 8) & 0xff) };
	uint8_t bos[2] = { 0, 0 };
	int g = gecikme_ms();

	if (rapor_yaz(dev, r, 2) < 0)
		return -1;
	uyu_ms(g);
	if (rapor_yaz(dev, bos, 2) < 0)
		return -1;
	uyu_ms(g);
	return 0;
}

/* ---------------------------------------------------------------- makro ayristirici */
enum { ADIM_TUS = 1, ADIM_YAZ, ADIM_FARE, ADIM_MEDYA, ADIM_BEKLE };

struct makro_adim {
	int tur;
	uint8_t tus_rapor[8];
	char metin[MAX_YAZ_KAR * 2 + 1];
	int trq;
	struct fare_is fare;
	uint16_t medya;
	int bekle_ms;
};

static char *kirp(char *s)
{
	char *e;

	while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
		s++;
	e = s + strlen(s);
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
		*--e = 0;
	return s;
}

static int varsayilan_trq(void)
{
	const char *d = getenv("KK_HID_DUZEN");
	return d && kucuk_esit(d, "trq");
}

static int adim_coz(char *satir, struct makro_adim *a)
{
	char *s = kirp(satir), *arg;

	memset(a, 0, sizeof(*a));
	if (!*s)
		return 0; /* bos parca */
	arg = s;
	while (*arg && *arg != ' ' && *arg != '\t')
		arg++;
	if (*arg) {
		*arg++ = 0;
		while (*arg == ' ' || *arg == '\t')
			arg++;
	}
	if (kucuk_esit(s, "tus")) {
		if (tus_ifade_coz(arg, a->tus_rapor) < 0)
			return -1;
		a->tur = ADIM_TUS;
		return 1;
	}
	if (kucuk_esit(s, "yaz")) {
		a->trq = varsayilan_trq();
		if (!strncmp(arg, "trq ", 4)) { a->trq = 1; arg += 4; }
		else if (!strncmp(arg, "us ", 3)) { a->trq = 0; arg += 3; }
		if (!*arg || strlen(arg) >= sizeof(a->metin) || metin_dogrula(arg, a->trq) < 0)
			return -1;
		strcpy(a->metin, arg);
		a->tur = ADIM_YAZ;
		return 1;
	}
	if (kucuk_esit(s, "fare")) {
		char *t[4] = { 0 };
		int nt = 0;
		char *p = arg;

		while (*p && nt < 4) {
			while (*p == ' ' || *p == '\t') p++;
			if (!*p) break;
			t[nt++] = p;
			while (*p && *p != ' ' && *p != '\t') p++;
			if (*p) *p++ = 0;
		}
		if (nt < 2 || nt > 4)
			return -1;
		if (sayi_oku(t[0], &a->fare.dx) < 0 || sayi_oku(t[1], &a->fare.dy) < 0)
			return -1;
		if (nt >= 3 && fare_dugme_coz(t[2], &a->fare.dugme, &a->fare.tik_tur) < 0)
			return -1;
		if (nt == 4 && sayi_oku(t[3], &a->fare.teker) < 0)
			return -1;
		a->tur = ADIM_FARE;
		return 1;
	}
	if (kucuk_esit(s, "medya")) {
		if (medya_kod_bul(arg, &a->medya) < 0)
			return -1;
		a->tur = ADIM_MEDYA;
		return 1;
	}
	if (kucuk_esit(s, "bekle")) {
		int ms;

		if (sayi_oku(arg, &ms) < 0 || ms < 1 || ms > MAX_BEKLE_MS)
			return -1;
		a->bekle_ms = ms;
		a->tur = ADIM_BEKLE;
		return 1;
	}
	return -1;
}

static int makro_coz(const char *dizi, struct makro_adim *adimlar, int *n_out)
{
	char b[1024];
	char *p, *son;
	int n = 0;

	if (!dizi || !*dizi || strlen(dizi) >= sizeof(b))
		return -1;
	strcpy(b, dizi);
	p = b;
	while (*p) {
		int r;

		son = strchr(p, ';');
		if (son)
			*son = 0;
		if (n >= MAX_MAKRO_ADIM)
			return -1;
		r = adim_coz(p, &adimlar[n]);
		if (r < 0)
			return -1;
		if (r > 0)
			n++;
		if (!son)
			break;
		p = son + 1;
	}
	if (n == 0)
		return -1;
	*n_out = n;
	return 0;
}

static int makro_calistir(const struct makro_adim *adimlar, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		const struct makro_adim *a = &adimlar[i];

		switch (a->tur) {
		case ADIM_TUS:
			if (klavye_rapor_gonder(a->tus_rapor) < 0) return -1;
			break;
		case ADIM_YAZ:
			if (metin_gonder(a->metin, a->trq) < 0) return -1;
			break;
		case ADIM_FARE:
			if (fare_gonder(&a->fare) < 0) return -1;
			break;
		case ADIM_MEDYA:
			if (medya_gonder(a->medya) < 0) return -1;
			break;
		case ADIM_BEKLE:
			uyu_ms(a->bekle_ms);
			break;
		}
	}
	return 0;
}

/* ---------------------------------------------------------------- durum + --dene */
static int durum_bas(void)
{
	const char *k = yol_al("KK_HID_KLAVYE", "/dev/hidg0");
	const char *f = yol_al("KK_HID_FARE", "/dev/hidg1");
	const char *m = yol_al("KK_HID_MEDYA", "/dev/hidg2");
	struct stat st;

	printf("gonderim=%d hidg0=%d hidg1=%d hidg2=%d\n",
	       gonderim_acik_mi(),
	       stat(k, &st) == 0 ? 1 : 0,
	       stat(f, &st) == 0 ? 1 : 0,
	       stat(m, &st) == 0 ? 1 : 0);
	return 0;
}

static int g_dn, g_dh;
#define DENE(k, ad) do { g_dn++; if (!(k)) { g_dh++; printf("HATA: %s\n", ad); } } while (0)

static ssize_t dosya_oku_ham(const char *p, uint8_t *b, size_t n)
{
	int fd = open(p, O_RDONLY);
	ssize_t r;

	if (fd < 0) return -1;
	r = read(fd, b, n);
	close(fd);
	return r;
}

static int dene(void)
{
	uint8_t r[8], m, k;
	struct makro_adim ad[MAX_MAKRO_ADIM];
	int na = 0;
	uint16_t mk = 0;
	char dir[] = "/tmp/kk-hid-dene.XXXXXX";
	char fa[128], f0[128], f1[128], f2[128];
	uint8_t buf[128];
	ssize_t n;
	int fd;

	/* 1. tus ayristirma */
	DENE(tus_ifade_coz("Win+L", r) == 0 && r[0] == 0x08 && r[2] == 0x0f && r[3] == 0, "Win+L");
	DENE(tus_ifade_coz("Ctrl+Alt+T", r) == 0 && r[0] == 0x05 && r[2] == 0x17, "Ctrl+Alt+T");
	DENE(tus_ifade_coz("Ctrl+Shift+Esc", r) == 0 && r[0] == 0x03 && r[2] == 0x29, "Ctrl+Shift+Esc");
	DENE(tus_ifade_coz("F12", r) == 0 && r[0] == 0 && r[2] == 0x45, "F12");
	DENE(tus_ifade_coz("0x04", r) == 0 && r[2] == 0x04, "hex 0x04");
	DENE(tus_ifade_coz("Alt+SysRq+S", r) < 0, "SysRq yasak");
	DENE(tus_ifade_coz("0x46", r) < 0, "hex 0x46 (SysRq) yasak");
	DENE(tus_ifade_coz("bilinmeyen", r) < 0, "bilinmeyen tus red");
	DENE(tus_ifade_coz("", r) < 0, "bos tus red");

	/* 2. US ve TRQ karakter esleme */
	DENE(kar_us('a', &m, &k) == 0 && m == 0 && k == 0x04, "us a");
	DENE(kar_us('A', &m, &k) == 0 && m == 0x02 && k == 0x04, "us A");
	DENE(kar_us('@', &m, &k) == 0 && m == 0x02 && k == 0x1f, "us @");
	DENE(kar_trq(0x011f, &m, &k) == 0 && m == 0 && k == 0x2f, "trq g-yumusak");
	DENE(kar_trq(0x0130, &m, &k) == 0 && m == 0x02 && k == 0x34, "trq buyuk I-noktali");
	DENE(kar_trq(0x0131, &m, &k) == 0 && m == 0 && k == 0x0c, "trq kucuk i-noktasiz");
	DENE(kar_trq('@', &m, &k) == 0 && m == 0x40 && k == 0x14, "trq @ AltGr+q");
	DENE(metin_dogrula("Merhaba 123!", 0) == 0, "us metin gecerli");
	DENE(metin_dogrula("Türkçe şğüöçİı", 1) == 0, "trq metin gecerli");
	DENE(metin_dogrula("Türkçe", 0) < 0, "us Turkce red");

	/* 3. medya */
	DENE(medya_kod_bul("ses+", &mk) == 0 && mk == 0x00e9, "medya ses+");
	DENE(medya_kod_bul("sessiz", &mk) == 0 && mk == 0x00e2, "medya sessiz");
	DENE(medya_kod_bul("oynat", &mk) == 0 && mk == 0x00cd, "medya oynat");
	DENE(medya_kod_bul("yok", &mk) < 0, "medya bilinmeyen red");

	/* 4. makro ayristirma */
	DENE(makro_coz("tus ctrl+alt+t; bekle 10; yaz htop; tus enter", ad, &na) == 0 && na == 4, "makro 4 adim");
	DENE(makro_coz("tus alt+sysrq+b", ad, &na) < 0, "makro sysrq red");
	DENE(makro_coz("bilinmeyen foo", ad, &na) < 0, "makro bilinmeyen komut red");
	DENE(makro_coz("bekle 99999", ad, &na) < 0, "makro asiri bekleme red");

	/* 5. guvenlik kapisi + ham rapor yazma */
	if (mkdtemp(dir)) {
		snprintf(fa, sizeof(fa), "%s/acik", dir);
		snprintf(f0, sizeof(f0), "%s/hidg0", dir);
		snprintf(f1, sizeof(f1), "%s/hidg1", dir);
		snprintf(f2, sizeof(f2), "%s/hidg2", dir);
		setenv("KK_HID_ANAHTAR", fa, 1);
		setenv("KK_HID_KLAVYE", f0, 1);
		setenv("KK_HID_FARE", f1, 1);
		setenv("KK_HID_MEDYA", f2, 1);
		setenv("KK_HID_GECIKME_MS", "0", 1);

		/* varsayilan kapali */
		DENE(gonderim_acik_mi() == 0, "anahtar dosya yokken kapali");
		fd = open(fa, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (fd >= 0) { if (write(fd, "0\n", 2) < 0) {} close(fd); }
		DENE(gonderim_acik_mi() == 0, "anahtar 0 iken kapali");

		/* anahtar 1 -> acik */
		fd = open(fa, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (fd >= 0) { if (write(fd, "1\n", 2) < 0) {} close(fd); }
		DENE(gonderim_acik_mi() == 1, "anahtar 1 iken acik");

		/* bos aygit dosyalari olustur */
		fd = open(f0, O_WRONLY | O_CREAT | O_TRUNC, 0600); if (fd >= 0) close(fd);
		fd = open(f1, O_WRONLY | O_CREAT | O_TRUNC, 0600); if (fd >= 0) close(fd);
		fd = open(f2, O_WRONLY | O_CREAT | O_TRUNC, 0600); if (fd >= 0) close(fd);

		/* Win+L -> 16 B (8 B bas + 8 B birak) */
		DENE(tus_ifade_coz("Win+L", r) == 0 && klavye_rapor_gonder(r) == 0, "Win+L gonder");
		n = dosya_oku_ham(f0, buf, sizeof(buf));
		DENE(n == 16 && buf[0] == 0x08 && buf[2] == 0x0f && buf[8] == 0 && buf[10] == 0, "Win+L 16B rapor dogru");

		/* Fare dx=300 dy=-150 -> 3 hareket raporu (127,127,46 ve -127,-23,0) + sol-tik (2 rapor) = 20 B */
		{
			struct fare_is fi = { .dx = 300, .dy = -150, .teker = 0, .dugme = 0, .tik_tur = FARE_SOL_TIK };
			DENE(fare_gonder(&fi) == 0, "fare parcalama+tik gonder");
			n = dosya_oku_ham(f1, buf, sizeof(buf));
			DENE(n == 20 && (int8_t)buf[1] == 127 && (int8_t)buf[2] == -127 &&
			     (int8_t)buf[5] == 127 && (int8_t)buf[6] == -23 &&
			     (int8_t)buf[9] == 46 && (int8_t)buf[10] == 0 &&
			     buf[12] == 1 && buf[16] == 0, "fare 20B parcali rapor+sol-tik dogru");
		}

		/* Medya ses+ -> 4 B (e9 00 + 00 00) */
		DENE(medya_gonder(0x00e9) == 0, "medya ses+ gonder");
		n = dosya_oku_ham(f2, buf, sizeof(buf));
		DENE(n == 4 && buf[0] == 0xe9 && buf[1] == 0x00 && buf[2] == 0 && buf[3] == 0, "medya 4B LE rapor dogru");

		unlink(fa); unlink(f0); unlink(f1); unlink(f2); rmdir(dir);
	} else {
		DENE(0, "gecici dizin");
	}

	printf("kk-hid --dene: %d denetim, %d hata\n", g_dn, g_dh);
	return g_dh ? 1 : 0;
}

static void kullanim(void)
{
	fprintf(stderr,
		"kullanim: kk-hid durum | dogrula <dizi> | --dene\n"
		"          kk-hid tus <ifade> | yaz [--duzen us|trq] <metin>\n"
		"          kk-hid fare <dx> <dy> [dugme] [teker] | medya <ad> | makro <dizi>\n");
}

static int kapidan_gec(void)
{
	if (!gonderim_acik_mi()) {
		fprintf(stderr, "kk-hid: HATA: gonderim kapali (%s != 1)\n",
			yol_al("KK_HID_ANAHTAR", "/run/kk-hid/gonderim-acik"));
		return 77;
	}
	return 0;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		kullanim();
		return 64;
	}
	if (!strcmp(argv[1], "--dene"))
		return dene();
	if (!strcmp(argv[1], "durum"))
		return durum_bas();
	if (!strcmp(argv[1], "dogrula")) {
		struct makro_adim ad[MAX_MAKRO_ADIM];
		int n = 0;

		if (argc != 3) { kullanim(); return 64; }
		if (makro_coz(argv[2], ad, &n) < 0) {
			fprintf(stderr, "kk-hid: gecersiz makro dizisi\n");
			return 65;
		}
		return 0;
	}
	if (!strcmp(argv[1], "tus")) {
		uint8_t r[8];
		int rc;

		if (argc != 3) { kullanim(); return 64; }
		if (tus_ifade_coz(argv[2], r) < 0) {
			fprintf(stderr, "kk-hid: HATA: gecersiz tus ifadesi: %s\n", argv[2]);
			return 65;
		}
		if ((rc = kapidan_gec()) != 0) return rc;
		return klavye_rapor_gonder(r) == 0 ? 0 : 1;
	}
	if (!strcmp(argv[1], "yaz")) {
		int trq = varsayilan_trq(), idx = 2, rc;

		if (argc == 5 && !strcmp(argv[2], "--duzen")) {
			if (kucuk_esit(argv[3], "trq")) trq = 1;
			else if (kucuk_esit(argv[3], "us")) trq = 0;
			else { fprintf(stderr, "kk-hid: HATA: gecersiz duzen: %s\n", argv[3]); return 64; }
			idx = 4;
		} else if (argc != 3) {
			kullanim();
			return 64;
		}
		if (metin_dogrula(argv[idx], trq) < 0) {
			fprintf(stderr, "kk-hid: HATA: metin secili duzende desteklenmiyor\n");
			return 65;
		}
		if ((rc = kapidan_gec()) != 0) return rc;
		return metin_gonder(argv[idx], trq) == 0 ? 0 : 1;
	}
	if (!strcmp(argv[1], "fare")) {
		struct fare_is f;
		int rc;

		memset(&f, 0, sizeof(f));
		if (argc < 4 || argc > 6) { kullanim(); return 64; }
		if (sayi_oku(argv[2], &f.dx) < 0 || sayi_oku(argv[3], &f.dy) < 0) {
			fprintf(stderr, "kk-hid: HATA: gecersiz fare koordinati\n");
			return 65;
		}
		if (argc >= 5 && fare_dugme_coz(argv[4], &f.dugme, &f.tik_tur) < 0) {
			fprintf(stderr, "kk-hid: HATA: gecersiz fare dugmesi: %s\n", argv[4]);
			return 65;
		}
		if (argc == 6 && sayi_oku(argv[5], &f.teker) < 0) {
			fprintf(stderr, "kk-hid: HATA: gecersiz tekerlek degeri\n");
			return 65;
		}
		if ((rc = kapidan_gec()) != 0) return rc;
		return fare_gonder(&f) == 0 ? 0 : 1;
	}
	if (!strcmp(argv[1], "medya")) {
		uint16_t mk;
		int rc;

		if (argc != 3) { kullanim(); return 64; }
		if (medya_kod_bul(argv[2], &mk) < 0) {
			fprintf(stderr, "kk-hid: HATA: bilinmeyen medya tusu: %s\n", argv[2]);
			return 65;
		}
		if ((rc = kapidan_gec()) != 0) return rc;
		return medya_gonder(mk) == 0 ? 0 : 1;
	}
	if (!strcmp(argv[1], "makro")) {
		struct makro_adim ad[MAX_MAKRO_ADIM];
		int n = 0, rc;

		if (argc != 3) { kullanim(); return 64; }
		if (makro_coz(argv[2], ad, &n) < 0) {
			fprintf(stderr, "kk-hid: HATA: gecersiz makro dizisi\n");
			return 65;
		}
		if ((rc = kapidan_gec()) != 0) return rc;
		return makro_calistir(ad, n) == 0 ? 0 : 1;
	}
	kullanim();
	return 64;
}
