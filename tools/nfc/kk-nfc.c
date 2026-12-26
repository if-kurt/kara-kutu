/*
 * Kara Kutu G168: NXP PN553 NFC kullanici alani NCI motoru (/usr/local/sbin/kk-nfc)
 *
 * Uc kip:
 *   1) Etiket oku  (NFC-A/B/F/V, T2T NTAG/Ultralight, T4T ISO-DEP, NDEF Text/URI)
 *   2) Etiket yaz  (T2T/T4T NDEF yazma + geri okuma dogrulamasi; kilitli/EMV red)
 *   3) Kart taklidi (T4T ISO-DEP HCE — YALNIZ /var/lib/kk-nfc/etiketler/ kayitli kendi etiketlerin)
 *
 * Guvenlik:
 *   - Acilista KAPALI; yalniz kullanici 'ac' deyince guc verilir; 'kapat' VEN=0 ile beslemeyi keser.
 *   - DLOAD asla acilmaz; HISEE / eSE (NFCEE) komutlari hic gonderilmez (cekirdek de engeller).
 */
#define _DEFAULT_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define KK_NFC_DEV_DEF		"/dev/kk-nfc"
#define KK_NFC_SYS_DEF		"/sys/kernel/kk_nfc"
#define KK_NFC_I2C4_KAPI_DEF	"/sys/devices/platform/soc/fff35000.i2c4-kapi/kapi"
#define KK_NFC_RUN_DIR_DEF	"/run/kk-nfc"
#define KK_NFC_TAG_DIR_DEF	"/var/lib/kk-nfc/etiketler"
#define KK_NFC_MAX_FRAME	258
#define KK_NFC_MAX_NDEF		240

static volatile sig_atomic_t g_dur;
static void sig_yakala(int s) { (void)s; g_dur = 1; }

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

static int parse_int_simple(const char *s, int def)
{
	if (!s || !*s) return def;
	int neg = 0, v = 0, any = 0;
	if (*s == '-') { neg = 1; s++; }
	while (*s >= '0' && *s <= '9') {
		v = v * 10 + (*s - '0');
		any = 1;
		s++;
	}
	return any ? (neg ? -v : v) : def;
}

static int hex_val(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static int hex_to_bytes(const char *hex, uint8_t *out, int max_out)
{
	int n = 0;
	if (!hex) return 0;
	while (hex[0] && hex[1] && n < max_out) {
		int hi = hex_val(hex[0]), lo = hex_val(hex[1]);
		if (hi < 0 || lo < 0) return -1;
		out[n++] = (uint8_t)((hi << 4) | lo);
		hex += 2;
	}
	return n;
}

static void bytes_to_hex(const uint8_t *in, int len, char *out, size_t out_sz)
{
	static const char hd[] = "0123456789ABCDEF";
	size_t pos = 0;
	for (int i = 0; i < len && pos + 2 < out_sz; i++) {
		out[pos++] = hd[(in[i] >> 4) & 0xF];
		out[pos++] = hd[in[i] & 0xF];
	}
	out[pos] = '\0';
}

static int guvenli_etiket_ad(const char *ad)
{
	size_t n = ad ? strlen(ad) : 0;
	if (n < 1 || n > 32) return 0;
	if (strstr(ad, "..")) return 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)ad[i];
		if (!(isalnum(c) || c == '-' || c == '_'))
			return 0;
	}
	return 1;
}

static int dosya_oku(const char *yol, char *buf, size_t sz)
{
	int fd = open(yol, O_RDONLY);
	if (fd < 0) return -1;
	ssize_t r = read(fd, buf, sz - 1);
	close(fd);
	if (r < 0) return -1;
	buf[r] = '\0';
	return (int)r;
}

static int dosya_yaz(const char *yol, const char *veri)
{
	int fd = open(yol, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) return -1;
	size_t l = strlen(veri);
	ssize_t w = write(fd, veri, l);
	close(fd);
	return (w == (ssize_t)l) ? 0 : -1;
}

static int sysfs_yaz(const char *yol, const char *veri)
{
	int fd = open(yol, O_WRONLY);
	if (fd < 0) return -1;
	size_t l = strlen(veri);
	ssize_t w = write(fd, veri, l);
	close(fd);
	return (w == (ssize_t)l) ? 0 : -1;
}

/* ---- NDEF (Well-Known Text 'T' & URI 'U') ---- */
static const char *const k_uri_onek[] = {
	"", "http://www.", "https://www.", "http://", "https://", "tel:",
	"mailto:", "ftp://anonymous:anonymous@", "ftp://ftp.", "ftps://",
	"sftp://", "smb://", "nfs://", "ftp://", "dav://", "news:",
	"telnet://", "imap:", "rtsp://", "urn:", "pop:", "sip:", "sips:",
	"tftp:", "btspp://", "btl2cap://", "btgoep://", "tcpobex://",
	"irdaobex://", "file://", "urn:epc:id:", "urn:epc:tag:",
	"urn:epc:pat:", "urn:epc:raw:", "urn:epc:", "urn:nfc:"
};

static int ndef_olustur_metin(const char *metin, uint8_t *out, int max_out)
{
	int mlen = (int)strlen(metin);
	int plen = 1 + 2 + mlen;	/* status(0x02) + "tr" + text */
	if (plen > 250 || 4 + plen > max_out) return -1;
	out[0] = 0xD1;			/* MB=1 ME=1 SR=1 TNF=1 (Well-Known) */
	out[1] = 0x01;			/* Type length = 1 */
	out[2] = (uint8_t)plen;
	out[3] = 'T';
	out[4] = 0x02;			/* UTF-8, lang len = 2 */
	out[5] = 't';
	out[6] = 'r';
	memcpy(out + 7, metin, (size_t)mlen);
	return 7 + mlen;
}

static int ndef_olustur_uri(const char *uri, uint8_t *out, int max_out)
{
	uint8_t kod = 0;
	const char *kalan = uri;
	size_t best = 0;
	for (size_t i = 1; i < sizeof(k_uri_onek) / sizeof(k_uri_onek[0]); i++) {
		size_t l = strlen(k_uri_onek[i]);
		if (l > best && strncmp(uri, k_uri_onek[i], l) == 0) {
			best = l;
			kod = (uint8_t)i;
			kalan = uri + l;
		}
	}
	int klen = (int)strlen(kalan);
	int plen = 1 + klen;
	if (plen > 250 || 4 + plen > max_out) return -1;
	out[0] = 0xD1;
	out[1] = 0x01;
	out[2] = (uint8_t)plen;
	out[3] = 'U';
	out[4] = kod;
	memcpy(out + 5, kalan, (size_t)klen);
	return 5 + klen;
}

static int ndef_coz(const uint8_t *in, int len, char *tip_out, size_t tip_sz,
		    char *metin_out, size_t metin_sz)
{
	if (!in || len < 4) return -1;
	uint8_t hdr = in[0];
	int sr = (hdr >> 4) & 1;
	int il = (hdr >> 3) & 1;
	int tnf = hdr & 7;
	int tlen = in[1];
	int pos = 2;
	int plen = 0;
	if (sr) {
		if (pos >= len) return -1;
		plen = in[pos++];
	} else {
		if (pos + 4 > len) return -1;
		plen = (in[pos] << 24) | (in[pos + 1] << 16) | (in[pos + 2] << 8) | in[pos + 3];
		pos += 4;
	}
	int idlen = 0;
	if (il) {
		if (pos >= len) return -1;
		idlen = in[pos++];
	}
	if (pos + tlen + idlen + plen > len || plen < 0) return -1;
	const uint8_t *type = in + pos;
	const uint8_t *pl = in + pos + tlen + idlen;

	if (tnf == 1 && tlen == 1 && type[0] == 'T' && plen >= 1) {
		int l_len = pl[0] & 0x3F;
		if (1 + l_len > plen) return -1;
		snprintf(tip_out, tip_sz, "metin");
		int t_len = plen - 1 - l_len;
		if ((size_t)t_len >= metin_sz) t_len = (int)metin_sz - 1;
		memcpy(metin_out, pl + 1 + l_len, (size_t)t_len);
		metin_out[t_len] = '\0';
		for (int i = 0; i < t_len; i++)
			if (metin_out[i] == '\r' || metin_out[i] == '\n' || metin_out[i] == '|')
				metin_out[i] = ' ';
		return 0;
	}
	if (tnf == 1 && tlen == 1 && type[0] == 'U' && plen >= 1) {
		uint8_t kod = pl[0];
		const char *pre = (kod < sizeof(k_uri_onek) / sizeof(k_uri_onek[0])) ? k_uri_onek[kod] : "";
		snprintf(tip_out, tip_sz, "uri");
		size_t pl_off = strlen(pre);
		snprintf(metin_out, metin_sz, "%s", pre);
		int klen = plen - 1;
		if (pl_off + (size_t)klen >= metin_sz) klen = (int)(metin_sz - 1 - pl_off);
		if (klen > 0) {
			memcpy(metin_out + pl_off, pl + 1, (size_t)klen);
			metin_out[pl_off + (size_t)klen] = '\0';
		}
		for (size_t i = 0; metin_out[i]; i++)
			if (metin_out[i] == '\r' || metin_out[i] == '\n' || metin_out[i] == '|')
				metin_out[i] = ' ';
		return 0;
	}
	snprintf(tip_out, tip_sz, "ham");
	bytes_to_hex(in, len > 48 ? 48 : len, metin_out, metin_sz);
	return 0;
}

/* Type 2 TLV helpers */
static int t2t_tlv_cikar(const uint8_t *mem, int mem_len, uint8_t *ndef, int max_ndef)
{
	int p = 0;
	while (p < mem_len) {
		uint8_t t = mem[p++];
		if (t == 0x00) continue;		/* NULL TLV */
		if (t == 0xFE) break;			/* Terminator TLV */
		if (p >= mem_len) break;
		int l = mem[p++];
		if (l == 0xFF) {
			if (p + 2 > mem_len) break;
			l = (mem[p] << 8) | mem[p + 1];
			p += 2;
		}
		if (p + l > mem_len) break;
		if (t == 0x03) {
			if (l > max_ndef) l = max_ndef;
			memcpy(ndef, mem + p, (size_t)l);
			return l;
		}
		p += l;
	}
	return -1;
}

static int t2t_tlv_paketle(const uint8_t *ndef, int ndef_len, uint8_t *out, int max_out)
{
	if (ndef_len <= 0 || ndef_len > 250) return -1;
	int raw = 2 + ndef_len + 1;
	int padded = (raw + 3) & ~3;
	if (padded > max_out) return -1;
	memset(out, 0, (size_t)padded);
	out[0] = 0x03;
	out[1] = (uint8_t)ndef_len;
	memcpy(out + 2, ndef, (size_t)ndef_len);
	out[2 + ndef_len] = 0xFE;
	return padded;
}

/* ---- Kayitli etiket yapisi ---- */
struct kk_etiket {
	char ad[40];
	char tip[16];
	char tek[16];
	uint8_t uid[10];
	int uid_len;
	uint8_t atqa[2];
	uint8_t sak;
	char ndef_tip[16];
	char ndef_metin[200];
	uint8_t ndef[KK_NFC_MAX_NDEF];
	int ndef_len;
};

static void etiket_dir_hazirla(void)
{
	const char *d = env_or("KK_NFC_TAG_DIR", KK_NFC_TAG_DIR_DEF);
	mkdir("/var/lib/kk-nfc", 0755);
	mkdir(d, 0755);
}

static int etiket_kaydet(const struct kk_etiket *e)
{
	if (!guvenli_etiket_ad(e->ad)) return -1;
	etiket_dir_hazirla();
	char yol[256], uid_h[32], ndef_h[KK_NFC_MAX_NDEF * 2 + 4], icerik[1536];
	snprintf(yol, sizeof(yol), "%s/%s.nfc", env_or("KK_NFC_TAG_DIR", KK_NFC_TAG_DIR_DEF), e->ad);
	bytes_to_hex(e->uid, e->uid_len, uid_h, sizeof(uid_h));
	bytes_to_hex(e->ndef, e->ndef_len, ndef_h, sizeof(ndef_h));
	snprintf(icerik, sizeof(icerik),
		 "KK_NFC_TAG=1\nAD=%s\nTIP=%s\nTEK=%s\nUID=%s\nATQA=%02X%02X\nSAK=%02X\nNDEF_TIP=%s\nNDEF_METIN=%s\nNDEF_HEX=%s\n",
		 e->ad, e->tip[0] ? e->tip : "T4T", e->tek[0] ? e->tek : "NFC-A",
		 uid_h[0] ? uid_h : "084B4B01", e->atqa[0], e->atqa[1], e->sak,
		 e->ndef_tip[0] ? e->ndef_tip : "bos", e->ndef_metin, ndef_h);
	return dosya_yaz(yol, icerik);
}

static int etiket_yukle(const char *ad, struct kk_etiket *e)
{
	if (!guvenli_etiket_ad(ad)) return -1;
	char yol[256], buf[2048];
	snprintf(yol, sizeof(yol), "%s/%s.nfc", env_or("KK_NFC_TAG_DIR", KK_NFC_TAG_DIR_DEF), ad);
	if (dosya_oku(yol, buf, sizeof(buf)) <= 0) return -1;
	memset(e, 0, sizeof(*e));
	int imzali = 0;
	char *p = buf;
	while (*p) {
		char *nl = strchr(p, '\n');
		if (nl) *nl = '\0';
		char *eq = strchr(p, '=');
		if (eq) {
			*eq++ = '\0';
			if (!strcmp(p, "KK_NFC_TAG") && !strcmp(eq, "1")) imzali = 1;
			else if (!strcmp(p, "AD")) snprintf(e->ad, sizeof(e->ad), "%.32s", eq);
			else if (!strcmp(p, "TIP")) snprintf(e->tip, sizeof(e->tip), "%.15s", eq);
			else if (!strcmp(p, "TEK")) snprintf(e->tek, sizeof(e->tek), "%.15s", eq);
			else if (!strcmp(p, "UID")) e->uid_len = hex_to_bytes(eq, e->uid, (int)sizeof(e->uid));
			else if (!strcmp(p, "ATQA")) hex_to_bytes(eq, e->atqa, 2);
			else if (!strcmp(p, "SAK")) { uint8_t b = 0; hex_to_bytes(eq, &b, 1); e->sak = b; }
			else if (!strcmp(p, "NDEF_TIP")) snprintf(e->ndef_tip, sizeof(e->ndef_tip), "%.15s", eq);
			else if (!strcmp(p, "NDEF_METIN")) snprintf(e->ndef_metin, sizeof(e->ndef_metin), "%.199s", eq);
			else if (!strcmp(p, "NDEF_HEX")) e->ndef_len = hex_to_bytes(eq, e->ndef, KK_NFC_MAX_NDEF);
		}
		if (!nl) break;
		p = nl + 1;
	}
	if (!imzali || !e->ad[0]) return -1;
	if (e->uid_len < 0) e->uid_len = 0;
	if (e->ndef_len < 0) e->ndef_len = 0;
	return 0;
}

/* ---- NCI transport ---- */
static int nci_gonder(int fd, const uint8_t *pkt, int len)
{
	ssize_t w = write(fd, pkt, (size_t)len);
	return (w == (ssize_t)len) ? 0 : -1;
}

static int nci_al(int fd, uint8_t *buf, int max_len, int timeout_ms)
{
	struct pollfd pfd = { .fd = fd, .events = POLLIN };
	int pr = poll(&pfd, 1, timeout_ms);
	if (pr <= 0) return pr == 0 ? 0 : -1;
	if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
	ssize_t r = read(fd, buf, (size_t)max_len);
	return (r > 0) ? (int)r : -1;
}

static int nci_komut(int fd, const uint8_t *cmd, int cmd_len,
		     uint8_t *rsp, int max_rsp, int timeout_ms)
{
	if (nci_gonder(fd, cmd, cmd_len) < 0) return -1;
	uint8_t want_gid = cmd[0] & 0x0F;
	uint8_t want_oid = cmd[1] & 0x3F;
	long bitis = mono_ms() + timeout_ms;
	while (mono_ms() < bitis && !g_dur) {
		int rem = (int)(bitis - mono_ms());
		if (rem <= 0) break;
		int r = nci_al(fd, rsp, max_rsp, rem > 250 ? 250 : rem);
		if (r <= 0) continue;
		if (r >= 3 && ((rsp[0] >> 5) & 7) == 2 &&
		    (rsp[0] & 0x0F) == want_gid && (rsp[1] & 0x3F) == want_oid)
			return r;
	}
	return -1;
}

/* RF Data exchange (ConnID=0) */
static int nci_rf_veri(int fd, const uint8_t *tx, int tx_len,
		       uint8_t *rx, int max_rx, int timeout_ms)
{
	if (tx_len < 1 || tx_len > 255) return -1;
	uint8_t pkt[KK_NFC_MAX_FRAME];
	pkt[0] = 0x00; pkt[1] = 0x00; pkt[2] = (uint8_t)tx_len;
	memcpy(pkt + 3, tx, (size_t)tx_len);
	if (nci_gonder(fd, pkt, 3 + tx_len) < 0) return -1;
	long bitis = mono_ms() + timeout_ms;
	while (mono_ms() < bitis && !g_dur) {
		int rem = (int)(bitis - mono_ms());
		if (rem <= 0) break;
		uint8_t f[KK_NFC_MAX_FRAME];
		int r = nci_al(fd, f, sizeof(f), rem > 200 ? 200 : rem);
		if (r <= 0) continue;
		if (r >= 3 && ((f[0] >> 5) & 7) == 0 && (f[0] & 0x0F) == 0) {
			int pl = f[2];
			if (3 + pl > r) pl = r - 3;
			if (pl > max_rx) pl = max_rx;
			memcpy(rx, f + 3, (size_t)pl);
			return pl;
		}
		if (r >= 3 && f[0] == 0x61 && f[1] == 0x06) /* RF_DEACTIVATE_NTF */
			return -2;
	}
	return -1;
}

struct nci_bilgi {
	uint8_t nci_ver;
	uint8_t mfr_id;
	uint8_t fw_maj, fw_min;
	int clk_out0_kullanildi;
};

static int nci_baslat(int fd, struct nci_bilgi *bi)
{
	uint8_t rsp[KK_NFC_MAX_FRAME];
	const uint8_t cmd_reset[] = { 0x20, 0x00, 0x01, 0x01 };
	memset(bi, 0, sizeof(*bi));

	int r = nci_komut(fd, cmd_reset, sizeof(cmd_reset), rsp, sizeof(rsp), 800);
	if (r < 4 || rsp[3] != 0x00) return -1;

	if (r >= 6 && rsp[2] >= 3) {
		/* NCI 1.x: CORE_RESET_RSP carries version directly */
		bi->nci_ver = rsp[4];
	} else {
		/* NCI 2.0: CORE_RESET_NTF follows immediately */
		uint8_t ntf[KK_NFC_MAX_FRAME];
		int nr = nci_al(fd, ntf, sizeof(ntf), 500);
		if (nr >= 6 && ntf[0] == 0x60 && ntf[1] == 0x00)
			bi->nci_ver = ntf[5];
		else
			bi->nci_ver = 0x20;
	}

	if (bi->nci_ver >= 0x20) {
		const uint8_t cmd_init2[] = { 0x20, 0x01, 0x02, 0x00, 0x00 };
		r = nci_komut(fd, cmd_init2, sizeof(cmd_init2), rsp, sizeof(rsp), 800);
	} else {
		const uint8_t cmd_init1[] = { 0x20, 0x01, 0x00 };
		r = nci_komut(fd, cmd_init1, sizeof(cmd_init1), rsp, sizeof(rsp), 800);
	}
	if (r < 8 || rsp[3] != 0x00) return -1;

	/* Extract manufacturer ID & firmware version from tail if present */
	if (r >= 8) {
		bi->mfr_id = rsp[r - 5];
		bi->fw_maj = rsp[r - 2];
		bi->fw_min = rsp[r - 1];
	}

	/* Activate NXP proprietary extensions (whitelisted 2F 02 00) */
	const uint8_t cmd_nxp[] = { 0x2F, 0x02, 0x00 };
	(void)nci_komut(fd, cmd_nxp, sizeof(cmd_nxp), rsp, sizeof(rsp), 400);
	return 0;
}

static void nci_rf_dur(int fd)
{
	uint8_t rsp[KK_NFC_MAX_FRAME];
	const uint8_t cmd_deact[] = { 0x21, 0x06, 0x01, 0x00 };
	(void)nci_komut(fd, cmd_deact, sizeof(cmd_deact), rsp, sizeof(rsp), 300);
}

/* ---- Type 4 Tag HCE (ISO 7816-4) State Machine ---- */
struct t4t_hce {
	int app_secili;
	int dosya;	/* 0=yok, 1=CC (E103), 2=NDEF (E104) */
	uint8_t cc[15];
	uint8_t ndef_dosya[2 + KK_NFC_MAX_NDEF];
	int ndef_dosya_len;
	int okuma_say;
};

static void t4t_hce_hazirla(struct t4t_hce *h, const uint8_t *ndef, int ndef_len)
{
	static const uint8_t cc_ro[15] = {
		0x00, 0x0F,	/* CCLEN = 15 */
		0x20,		/* Mapping Version 2.0 */
		0x00, 0x3B,	/* MLe = 59 B */
		0x00, 0x34,	/* MLc = 52 B */
		0x04, 0x06,	/* NDEF File Control TLV (T=04, L=06) */
		0xE1, 0x04,	/* NDEF File ID */
		0x04, 0x00,	/* Max NDEF size = 1024 B */
		0x00,		/* Read access: free */
		0xFF		/* Write access: read-only (tamper-proof) */
	};
	memset(h, 0, sizeof(*h));
	memcpy(h->cc, cc_ro, sizeof(h->cc));
	if (ndef_len < 0) ndef_len = 0;
	if (ndef_len > KK_NFC_MAX_NDEF) ndef_len = KK_NFC_MAX_NDEF;
	h->ndef_dosya[0] = (uint8_t)((ndef_len >> 8) & 0xFF);
	h->ndef_dosya[1] = (uint8_t)(ndef_len & 0xFF);
	if (ndef_len > 0)
		memcpy(h->ndef_dosya + 2, ndef, (size_t)ndef_len);
	h->ndef_dosya_len = 2 + ndef_len;
}

static int t4t_hce_isle(struct t4t_hce *h, const uint8_t *apdu, int len,
			uint8_t *out, int max_out)
{
	static const uint8_t ndef_aid[7] = { 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01 };
	if (len < 4 || max_out < 2) return -1;
	uint8_t cla = apdu[0], ins = apdu[1], p1 = apdu[2], p2 = apdu[3];

	/* SELECT (INS=0xA4) */
	if (cla == 0x00 && ins == 0xA4) {
		if (p1 == 0x04 && len >= 5) {
			int lc = apdu[4];
			if (lc == 7 && len >= 5 + 7 && memcmp(apdu + 5, ndef_aid, 7) == 0) {
				h->app_secili = 1;
				h->dosya = 0;
				out[0] = 0x90; out[1] = 0x00;
				return 2;
			}
			out[0] = 0x6A; out[1] = 0x82;
			return 2;
		}
		if (p1 == 0x00 && p2 == 0x0C && h->app_secili && len >= 7 && apdu[4] == 2) {
			if (apdu[5] == 0xE1 && apdu[6] == 0x03) {
				h->dosya = 1;
				out[0] = 0x90; out[1] = 0x00;
				return 2;
			}
			if (apdu[5] == 0xE1 && apdu[6] == 0x04) {
				h->dosya = 2;
				out[0] = 0x90; out[1] = 0x00;
				return 2;
			}
			out[0] = 0x6A; out[1] = 0x82;
			return 2;
		}
		out[0] = 0x6A; out[1] = 0x86;
		return 2;
	}

	/* READ BINARY (INS=0xB0) */
	if (cla == 0x00 && ins == 0xB0) {
		if (!h->app_secili || h->dosya == 0) {
			out[0] = 0x69; out[1] = 0x85;
			return 2;
		}
		int off = (p1 << 8) | p2;
		int le = (len >= 5) ? apdu[4] : 0;
		const uint8_t *src = (h->dosya == 1) ? h->cc : h->ndef_dosya;
		int slen = (h->dosya == 1) ? (int)sizeof(h->cc) : h->ndef_dosya_len;
		if (off >= slen) {
			out[0] = 0x6B; out[1] = 0x00;
			return 2;
		}
		int avail = slen - off;
		int n = (le == 0 || le > avail) ? avail : le;
		if (n + 2 > max_out) n = max_out - 2;
		memcpy(out, src + off, (size_t)n);
		out[n] = 0x90; out[n + 1] = 0x00;
		if (h->dosya == 2 && off >= 2)
			h->okuma_say++;
		return n + 2;
	}

	/* UPDATE BINARY (INS=0xD6) -> always read-only rejected */
	if (cla == 0x00 && ins == 0xD6) {
		out[0] = 0x69; out[1] = 0x82;
		return 2;
	}

	out[0] = 0x6D; out[1] = 0x00;
	return 2;
}

/* ---- Power & status commands ---- */
static int i2c4_ve_aygit_hazirla(void)
{
	const char *dev = env_or("KK_NFC_DEV", KK_NFC_DEV_DEF);
	if (access(dev, F_OK) == 0) return 0;

	const char *kapi = env_or("KK_NFC_I2C4_KAPI", KK_NFC_I2C4_KAPI_DEF);
	char b[256] = "";
	if (dosya_oku(kapi, b, sizeof(b)) > 0 && strstr(b, "BEKLIYOR")) {
		if (sysfs_yaz(kapi, "ac") < 0) return -1;
	}
	for (int i = 0; i < 30; i++) {
		if (access(dev, F_OK) == 0) return 0;
		usleep(50000);
	}
	return -1;
}

static int cmd_ac(void)
{
	if (i2c4_ve_aygit_hazirla() < 0) {
		printf("NFC|HATA|I2C4 kapisi veya /dev/kk-nfc hazir degil\n");
		return 1;
	}
	char sys_guc[128], sys_clk[128], run_dur[128];
	snprintf(sys_guc, sizeof(sys_guc), "%s/guc", env_or("KK_NFC_SYS", KK_NFC_SYS_DEF));
	snprintf(sys_clk, sizeof(sys_clk), "%s/clk_out0", env_or("KK_NFC_SYS", KK_NFC_SYS_DEF));
	snprintf(run_dur, sizeof(run_dur), "%s/durum", env_or("KK_NFC_RUN_DIR", KK_NFC_RUN_DIR_DEF));

	/* Attempt 1: PMU auto clock (clk_out0=0, 4.9 pmu_hi6555v200); Attempt 2: clk_out0=1 */
	struct nci_bilgi bi;
	int ok = 0;
	for (int den = 0; den < 2; den++) {
		(void)sysfs_yaz(sys_guc, "0");
		usleep(20000);
		(void)sysfs_yaz(sys_clk, den == 0 ? "0" : "1");
		if (sysfs_yaz(sys_guc, "1") < 0) continue;
		usleep(30000);
		int fd = open(env_or("KK_NFC_DEV", KK_NFC_DEV_DEF), O_RDWR);
		if (fd < 0) continue;
		if (nci_baslat(fd, &bi) == 0) {
			bi.clk_out0_kullanildi = den;
			close(fd);
			ok = 1;
			break;
		}
		close(fd);
	}
	if (!ok) {
		(void)sysfs_yaz(sys_guc, "0");
		printf("NFC|HATA|PN553 NCI yanit vermedi (besleme kesildi)\n");
		return 1;
	}
	mkdir(env_or("KK_NFC_RUN_DIR", KK_NFC_RUN_DIR_DEF), 0755);
	char dmetin[256];
	snprintf(dmetin, sizeof(dmetin), "acik=1 nci=%u.%u mfr=0x%02x fw=%u.%u clk_out0=%d\n",
		 (bi.nci_ver >> 4) & 0xF, bi.nci_ver & 0xF,
		 bi.mfr_id, bi.fw_maj, bi.fw_min, bi.clk_out0_kullanildi);
	dosya_yaz(run_dur, dmetin);
	printf("NFC|ACIK|NXP PN553 NCI %u.%u (mfr=0x%02x fw=%u.%u clk_out0=%d)\n",
	       (bi.nci_ver >> 4) & 0xF, bi.nci_ver & 0xF,
	       bi.mfr_id, bi.fw_maj, bi.fw_min, bi.clk_out0_kullanildi);
	return 0;
}

static int cmd_kapat(void)
{
	char sys_guc[128], run_dur[128];
	snprintf(sys_guc, sizeof(sys_guc), "%s/guc", env_or("KK_NFC_SYS", KK_NFC_SYS_DEF));
	snprintf(run_dur, sizeof(run_dur), "%s/durum", env_or("KK_NFC_RUN_DIR", KK_NFC_RUN_DIR_DEF));

	int fd = open(env_or("KK_NFC_DEV", KK_NFC_DEV_DEF), O_RDWR | O_NONBLOCK);
	if (fd >= 0) {
		nci_rf_dur(fd);
		close(fd);
	}
	(void)sysfs_yaz(sys_guc, "0");
	unlink(run_dur);
	printf("NFC|KAPALI|Yonga beslemesi kesik (VEN=0)\n");
	return 0;
}

static int etiket_say(void)
{
	DIR *d = opendir(env_or("KK_NFC_TAG_DIR", KK_NFC_TAG_DIR_DEF));
	if (!d) return 0;
	int n = 0;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		size_t l = strlen(de->d_name);
		if (l > 4 && strcmp(de->d_name + l - 4, ".nfc") == 0) n++;
	}
	closedir(d);
	return n;
}

static int cmd_durum(void)
{
	char sys_dur[128], run_dur[128], kb[256] = "", rb[256] = "";
	snprintf(sys_dur, sizeof(sys_dur), "%s/durum", env_or("KK_NFC_SYS", KK_NFC_SYS_DEF));
	snprintf(run_dur, sizeof(run_dur), "%s/durum", env_or("KK_NFC_RUN_DIR", KK_NFC_RUN_DIR_DEF));
	int k_ok = dosya_oku(sys_dur, kb, sizeof(kb)) > 0;
	int acik = k_ok && strstr(kb, "acik=1") != NULL;
	(void)dosya_oku(run_dur, rb, sizeof(rb));
	rb[strcspn(rb, "\r\n")] = '\0';
	kb[strcspn(kb, "\r\n")] = '\0';
	printf("NFC_DURUM|%s|etiket=%d|%s|%s\n",
	       acik ? "ACIK" : "KAPALI", etiket_say(),
	       rb[0] ? rb : "besleme=kesik",
	       k_ok ? kb : "i2c4=bekliyor");
	return 0;
}

/* ---- RF Discovery setup ---- */
static int nci_poll_baslat(int fd)
{
	uint8_t rsp[KK_NFC_MAX_FRAME];
	const uint8_t map_cmd[] = {
		0x21, 0x00, 0x0D, 0x04,
		0x01, 0x01, 0x01,	/* T1T -> Frame */
		0x02, 0x01, 0x01,	/* T2T -> Frame */
		0x03, 0x01, 0x01,	/* T3T -> Frame */
		0x04, 0x01, 0x02	/* ISO-DEP -> ISO-DEP */
	};
	if (nci_komut(fd, map_cmd, sizeof(map_cmd), rsp, sizeof(rsp), 600) < 4 || rsp[3] != 0x00)
		return -1;

	/* Poll NFC-A, NFC-B, NFC-F, NFC-V (fallback to A/B/F if V rejected) */
	const uint8_t disc4[] = { 0x21, 0x03, 0x09, 0x04, 0x00, 0x01, 0x01, 0x01, 0x02, 0x01, 0x06, 0x01 };
	if (nci_komut(fd, disc4, sizeof(disc4), rsp, sizeof(rsp), 600) >= 4 && rsp[3] == 0x00)
		return 0;
	const uint8_t disc3[] = { 0x21, 0x03, 0x07, 0x03, 0x00, 0x01, 0x01, 0x01, 0x02, 0x01 };
	if (nci_komut(fd, disc3, sizeof(disc3), rsp, sizeof(rsp), 600) >= 4 && rsp[3] == 0x00)
		return 0;
	return -1;
}

static void rf_ntf_coz(const uint8_t *ntf, int len, struct kk_etiket *e, uint8_t *proto_out)
{
	memset(e, 0, sizeof(*e));
	if (len < 12) return;
	/* RF_INTF_ACTIVATED_NTF: [3]=disc_id, [4]=intf, [5]=proto, [6]=tech_mode, [7]=max_pl, [8]=credits, [9]=tech_par_len */
	uint8_t proto = ntf[5];
	uint8_t mode = ntf[6];
	int par_len = ntf[9];
	const uint8_t *par = ntf + 10;
	*proto_out = proto;

	if (proto == 0x02) snprintf(e->tip, sizeof(e->tip), "T2T");
	else if (proto == 0x04) snprintf(e->tip, sizeof(e->tip), "T4T");
	else if (proto == 0x03) snprintf(e->tip, sizeof(e->tip), "T3T");
	else if (proto == 0x06) snprintf(e->tip, sizeof(e->tip), "T5T");
	else if (proto == 0x80) snprintf(e->tip, sizeof(e->tip), "MIFARE");
	else snprintf(e->tip, sizeof(e->tip), "P%02X", proto);

	if (mode == 0x00) {
		snprintf(e->tek, sizeof(e->tek), "NFC-A");
		if (10 + par_len <= len && par_len >= 4) {
			e->atqa[0] = par[0]; e->atqa[1] = par[1];
			int ulen = par[2];
			if (ulen > 10) ulen = 10;
			if (3 + ulen <= par_len) {
				memcpy(e->uid, par + 3, (size_t)ulen);
				e->uid_len = ulen;
				if (3 + ulen + 1 < par_len && par[3 + ulen] >= 1)
					e->sak = par[3 + ulen + 1];
			}
		}
	} else if (mode == 0x01) {
		snprintf(e->tek, sizeof(e->tek), "NFC-B");
		if (10 + par_len <= len && par_len >= 6) {
			memcpy(e->uid, par + 2, 4);
			e->uid_len = 4;
		}
	} else if (mode == 0x02) {
		snprintf(e->tek, sizeof(e->tek), "NFC-F");
		if (10 + par_len <= len && par_len >= 12) {
			memcpy(e->uid, par + 4, 8);
			e->uid_len = 8;
		}
	} else if (mode == 0x06) {
		snprintf(e->tek, sizeof(e->tek), "NFC-V");
		if (10 + par_len <= len && par_len >= 10) {
			memcpy(e->uid, par + 2, 8);
			e->uid_len = 8;
		}
	} else {
		snprintf(e->tek, sizeof(e->tek), "M%02X", mode);
	}
}

/* ---- Mode 1: Read Tag ---- */
static void t2t_ndef_oku(int fd, struct kk_etiket *e)
{
	uint8_t mem[192];
	int got = 0;
	for (uint8_t pg = 4; pg < 48 && got + 16 <= (int)sizeof(mem); pg += 4) {
		uint8_t cmd[2] = { 0x30, pg };
		uint8_t rx[32];
		int r = nci_rf_veri(fd, cmd, 2, rx, sizeof(rx), 400);
		if (r < 16) break;
		memcpy(mem + got, rx, 16);
		got += 16;
		if (memchr(rx, 0xFE, 16)) break;
	}
	if (got > 0) {
		int nl = t2t_tlv_cikar(mem, got, e->ndef, KK_NFC_MAX_NDEF);
		if (nl > 0) {
			e->ndef_len = nl;
			ndef_coz(e->ndef, e->ndef_len, e->ndef_tip, sizeof(e->ndef_tip),
				 e->ndef_metin, sizeof(e->ndef_metin));
		}
	}
}

static void t4t_ndef_oku(int fd, struct kk_etiket *e)
{
	static const uint8_t sel_app[] = { 0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01, 0x00 };
	static const uint8_t sel_ndef[] = { 0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x04 };
	static const uint8_t rd_len[] = { 0x00, 0xB0, 0x00, 0x00, 0x02 };
	uint8_t rx[256];
	int r = nci_rf_veri(fd, sel_app, sizeof(sel_app), rx, sizeof(rx), 500);
	if (r < 2 || rx[r - 2] != 0x90 || rx[r - 1] != 0x00) return;
	r = nci_rf_veri(fd, sel_ndef, sizeof(sel_ndef), rx, sizeof(rx), 500);
	if (r < 2 || rx[r - 2] != 0x90 || rx[r - 1] != 0x00) return;
	r = nci_rf_veri(fd, rd_len, sizeof(rd_len), rx, sizeof(rx), 500);
	if (r < 4 || rx[r - 2] != 0x90 || rx[r - 1] != 0x00) return;
	int nlen = (rx[0] << 8) | rx[1];
	if (nlen <= 0 || nlen > KK_NFC_MAX_NDEF) return;
	int off = 0;
	while (off < nlen) {
		int ch = nlen - off;
		if (ch > 50) ch = 50;
		uint8_t rd[5] = { 0x00, 0xB0, (uint8_t)((2 + off) >> 8), (uint8_t)((2 + off) & 0xFF), (uint8_t)ch };
		r = nci_rf_veri(fd, rd, 5, rx, sizeof(rx), 500);
		if (r < ch + 2 || rx[r - 2] != 0x90 || rx[r - 1] != 0x00) return;
		memcpy(e->ndef + off, rx, (size_t)ch);
		off += ch;
	}
	e->ndef_len = nlen;
	ndef_coz(e->ndef, e->ndef_len, e->ndef_tip, sizeof(e->ndef_tip),
		 e->ndef_metin, sizeof(e->ndef_metin));
}

static int cmd_oku(int sure_sn, const char *kaydet_ad)
{
	if (sure_sn < 1) sure_sn = 1;
	if (sure_sn > 60) sure_sn = 60;
	int fd = open(env_or("KK_NFC_DEV", KK_NFC_DEV_DEF), O_RDWR);
	if (fd < 0) {
		printf("OKU_HATA|NFC kapali (once acin)\n");
		return 1;
	}
	struct nci_bilgi bi;
	if (nci_baslat(fd, &bi) < 0 || nci_poll_baslat(fd) < 0) {
		close(fd);
		printf("OKU_HATA|NCI poll baslatilamadi\n");
		return 1;
	}

	long bitis = mono_ms() + sure_sn * 1000L;
	uint8_t f[KK_NFC_MAX_FRAME];
	int buldu = 0;
	struct kk_etiket e;
	uint8_t proto = 0;

	while (mono_ms() < bitis && !g_dur) {
		int rem = (int)(bitis - mono_ms());
		int r = nci_al(fd, f, sizeof(f), rem > 250 ? 250 : rem);
		if (r >= 12 && f[0] == 0x61 && f[1] == 0x05) {
			rf_ntf_coz(f, r, &e, &proto);
			if (proto == 0x02) t2t_ndef_oku(fd, &e);
			else if (proto == 0x04) t4t_ndef_oku(fd, &e);
			buldu = 1;
			break;
		}
	}
	nci_rf_dur(fd);
	close(fd);

	if (!buldu) {
		printf("OKU_BOS|%d sn icinde etiket algilanmadi\n", sure_sn);
		return 0;
	}
	char uid_h[32];
	bytes_to_hex(e.uid, e.uid_len, uid_h, sizeof(uid_h));
	if (kaydet_ad && kaydet_ad[0]) {
		snprintf(e.ad, sizeof(e.ad), "%.32s", kaydet_ad);
		etiket_kaydet(&e);
	}
	printf("OKU_TAMAM|%s|%s|%s|%02X%02X|%02X|%s|%s\n",
	       e.tip, e.tek, uid_h, e.atqa[0], e.atqa[1], e.sak,
	       e.ndef_tip[0] ? e.ndef_tip : "bos",
	       e.ndef_metin[0] ? e.ndef_metin : "(NDEF yok)");
	return 0;
}

/* ---- Mode 2: Write Tag (with mandatory read-back verify) ---- */
static int t2t_yaz_ve_dogrula(int fd, const uint8_t *ndef, int ndef_len)
{
	/* Read pages 0..3 first to verify Capability Container (page 3) */
	uint8_t hdr_cmd[2] = { 0x30, 0x00 }, p03[32];
	int r = nci_rf_veri(fd, hdr_cmd, 2, p03, sizeof(p03), 400);
	if (r < 16) return -1;
	uint8_t *cc = p03 + 12;
	if (cc[0] != 0xE1) return -2;		/* Not NDEF-formatted T2T */
	if ((cc[3] & 0x0F) != 0x00) return -3;	/* Read-only / locked tag */
	int kapasite = (int)cc[2] * 8;

	uint8_t tlv[256];
	int tlv_len = t2t_tlv_paketle(ndef, ndef_len, tlv, sizeof(tlv));
	if (tlv_len < 0 || tlv_len > kapasite) return -4;

	for (int off = 0; off < tlv_len; off += 4) {
		uint8_t pg = (uint8_t)(4 + off / 4);
		uint8_t wr[6] = { 0xA2, pg, tlv[off], tlv[off + 1], tlv[off + 2], tlv[off + 3] };
		uint8_t ack[16];
		r = nci_rf_veri(fd, wr, 6, ack, sizeof(ack), 500);
		if (r < 1) return -5;
	}

	/* Read-back verification */
	for (int off = 0; off < tlv_len; off += 16) {
		uint8_t pg = (uint8_t)(4 + off / 4);
		uint8_t rd[2] = { 0x30, pg };
		uint8_t rb[32];
		r = nci_rf_veri(fd, rd, 2, rb, sizeof(rb), 400);
		if (r < 16) return -6;
		int cmp = (tlv_len - off < 16) ? (tlv_len - off) : 16;
		if (memcmp(rb, tlv + off, (size_t)cmp) != 0) return -7;
	}
	return 0;
}

static int t4t_yaz_ve_dogrula(int fd, const uint8_t *ndef, int ndef_len)
{
	static const uint8_t sel_app[] = { 0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01, 0x00 };
	static const uint8_t sel_cc[]  = { 0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x03 };
	static const uint8_t rd_cc[]   = { 0x00, 0xB0, 0x00, 0x00, 0x0F };
	static const uint8_t sel_nd[]  = { 0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x04 };
	uint8_t rx[256];
	int r = nci_rf_veri(fd, sel_app, sizeof(sel_app), rx, sizeof(rx), 500);
	if (r < 2 || rx[r - 2] != 0x90 || rx[r - 1] != 0x00) return -2;
	r = nci_rf_veri(fd, sel_cc, sizeof(sel_cc), rx, sizeof(rx), 500);
	if (r < 2 || rx[r - 2] != 0x90 || rx[r - 1] != 0x00) return -2;
	r = nci_rf_veri(fd, rd_cc, sizeof(rd_cc), rx, sizeof(rx), 500);
	if (r < 17 || rx[r - 2] != 0x90 || rx[r - 1] != 0x00) return -2;
	if (rx[14] != 0x00) return -3;	/* Write locked */
	int max_sz = (rx[11] << 8) | rx[12];
	if (ndef_len + 2 > max_sz) return -4;

	r = nci_rf_veri(fd, sel_nd, sizeof(sel_nd), rx, sizeof(rx), 500);
	if (r < 2 || rx[r - 2] != 0x90 || rx[r - 1] != 0x00) return -5;
	/* NLEN=0 -> write payload -> NLEN=len */
	uint8_t zlen[7] = { 0x00, 0xD6, 0x00, 0x00, 0x02, 0x00, 0x00 };
	r = nci_rf_veri(fd, zlen, 7, rx, sizeof(rx), 500);
	if (r < 2 || rx[r - 2] != 0x90 || rx[r - 1] != 0x00) return -5;
	for (int off = 0; off < ndef_len; off += 48) {
		int ch = ndef_len - off;
		if (ch > 48) ch = 48;
		uint8_t upd[5 + 48];
		upd[0] = 0x00; upd[1] = 0xD6;
		upd[2] = (uint8_t)((2 + off) >> 8); upd[3] = (uint8_t)((2 + off) & 0xFF);
		upd[4] = (uint8_t)ch;
		memcpy(upd + 5, ndef + off, (size_t)ch);
		r = nci_rf_veri(fd, upd, 5 + ch, rx, sizeof(rx), 500);
		if (r < 2 || rx[r - 2] != 0x90 || rx[r - 1] != 0x00) return -5;
	}
	uint8_t flen[7] = { 0x00, 0xD6, 0x00, 0x00, 0x02, (uint8_t)(ndef_len >> 8), (uint8_t)(ndef_len & 0xFF) };
	r = nci_rf_veri(fd, flen, 7, rx, sizeof(rx), 500);
	if (r < 2 || rx[r - 2] != 0x90 || rx[r - 1] != 0x00) return -5;

	/* Read-back verify */
	for (int off = 0; off < ndef_len; off += 48) {
		int ch = ndef_len - off;
		if (ch > 48) ch = 48;
		uint8_t rd[5] = { 0x00, 0xB0, (uint8_t)((2 + off) >> 8), (uint8_t)((2 + off) & 0xFF), (uint8_t)ch };
		r = nci_rf_veri(fd, rd, 5, rx, sizeof(rx), 500);
		if (r < ch + 2 || memcmp(rx, ndef + off, (size_t)ch) != 0) return -7;
	}
	return 0;
}

static int cmd_yaz(const char *kip, const char *deger, int sure_sn)
{
	uint8_t ndef[KK_NFC_MAX_NDEF];
	int ndef_len = -1;
	if (!strcmp(kip, "metin"))
		ndef_len = ndef_olustur_metin(deger, ndef, sizeof(ndef));
	else if (!strcmp(kip, "uri"))
		ndef_len = ndef_olustur_uri(deger, ndef, sizeof(ndef));
	else if (!strcmp(kip, "dosya")) {
		struct kk_etiket e;
		if (etiket_yukle(deger, &e) == 0 && e.ndef_len > 0) {
			memcpy(ndef, e.ndef, (size_t)e.ndef_len);
			ndef_len = e.ndef_len;
		}
	}
	if (ndef_len <= 0) {
		printf("YAZ_HATA|Gecersiz NDEF verisi\n");
		return 2;
	}
	if (sure_sn < 1) sure_sn = 1;
	if (sure_sn > 60) sure_sn = 60;

	int fd = open(env_or("KK_NFC_DEV", KK_NFC_DEV_DEF), O_RDWR);
	if (fd < 0) {
		printf("YAZ_HATA|NFC kapali (once acin)\n");
		return 1;
	}
	struct nci_bilgi bi;
	if (nci_baslat(fd, &bi) < 0 || nci_poll_baslat(fd) < 0) {
		close(fd);
		printf("YAZ_HATA|NCI poll baslatilamadi\n");
		return 1;
	}

	long bitis = mono_ms() + sure_sn * 1000L;
	uint8_t f[KK_NFC_MAX_FRAME];
	int wr_rc = -99;
	struct kk_etiket e;
	uint8_t proto = 0;

	while (mono_ms() < bitis && !g_dur) {
		int rem = (int)(bitis - mono_ms());
		int r = nci_al(fd, f, sizeof(f), rem > 250 ? 250 : rem);
		if (r >= 12 && f[0] == 0x61 && f[1] == 0x05) {
			rf_ntf_coz(f, r, &e, &proto);
			if (proto == 0x02) wr_rc = t2t_yaz_ve_dogrula(fd, ndef, ndef_len);
			else if (proto == 0x04) wr_rc = t4t_yaz_ve_dogrula(fd, ndef, ndef_len);
			else wr_rc = -2;
			break;
		}
	}
	nci_rf_dur(fd);
	close(fd);

	if (wr_rc == -99) {
		printf("YAZ_BOS|%d sn icinde etiket algilanmadi\n", sure_sn);
		return 0;
	}
	if (wr_rc == 0) {
		char uid_h[32];
		bytes_to_hex(e.uid, e.uid_len, uid_h, sizeof(uid_h));
		printf("YAZ_TAMAM|%s|%s|%d B yazildi ve geri okunarak dogrulandi\n", e.tip, uid_h, ndef_len);
		return 0;
	}
	printf("YAZ_HATA|Yazma reddedildi/basarisiz (%d: %s)\n", wr_rc,
	       wr_rc == -3 ? "etiket kilitli/salt okunur" :
	       wr_rc == -2 ? "desteklenmeyen veya NDEF'siz kart" :
	       wr_rc == -7 ? "geri okuma uyusmadi" : "I/O hatasi");
	return 1;
}

/* ---- Mode 3: Card Emulation (ONLY saved local tags, DH-only routing) ---- */
static int cmd_taklit(const char *ad, int sure_sn)
{
	struct kk_etiket e;
	if (etiket_yukle(ad, &e) < 0 || e.ndef_len <= 0) {
		printf("TAKLIT_HATA|Kayitli gecerli etiket bulunamadi (%s)\n", ad ? ad : "");
		return 2;
	}
	if (sure_sn < 1) sure_sn = 1;
	if (sure_sn > 120) sure_sn = 120;

	int fd = open(env_or("KK_NFC_DEV", KK_NFC_DEV_DEF), O_RDWR);
	if (fd < 0) {
		printf("TAKLIT_HATA|NFC kapali (once acin)\n");
		return 1;
	}
	struct nci_bilgi bi;
	uint8_t rsp[KK_NFC_MAX_FRAME];
	if (nci_baslat(fd, &bi) < 0) {
		close(fd);
		printf("TAKLIT_HATA|NCI baslatilamadi\n");
		return 1;
	}

	/* Configure NFC-A Listen parameters (Type 4 ISO-DEP) */
	uint8_t uid[7] = { 0x08, 0x4B, 0x4B, 0x01 };
	int ulen = 4;
	if (e.uid_len == 4 || e.uid_len == 7) {
		memcpy(uid, e.uid, (size_t)e.uid_len);
		ulen = e.uid_len;
	}
	uint8_t cfg[40];
	int cp = 0;
	cfg[cp++] = 0x20; cfg[cp++] = 0x02; cfg[cp++] = 0; /* len filled below */
	cfg[cp++] = 4;					   /* 4 parameters */
	cfg[cp++] = 0x30; cfg[cp++] = 1; cfg[cp++] = 0x04; /* LA_BIT_FRAME_SDD */
	cfg[cp++] = 0x31; cfg[cp++] = 1; cfg[cp++] = 0x00; /* LA_PLATFORM_CONFIG */
	cfg[cp++] = 0x32; cfg[cp++] = 1; cfg[cp++] = 0x20; /* LA_SEL_INFO = ISO-DEP */
	cfg[cp++] = 0x33; cfg[cp++] = (uint8_t)ulen;       /* LA_NFCID1 */
	memcpy(cfg + cp, uid, (size_t)ulen); cp += ulen;
	cfg[2] = (uint8_t)(cp - 3);
	if (nci_komut(fd, cfg, cp, rsp, sizeof(rsp), 600) < 4 || rsp[3] != 0x00) {
		close(fd);
		printf("TAKLIT_HATA|Listen yapilandirmasi basarisiz\n");
		return 1;
	}

	/* Listen Mode Routing: ISO-DEP protocol & NFC-A tech -> DH (0x00) ONLY! */
	const uint8_t rt_cmd[] = {
		0x21, 0x01, 0x0C,
		0x00,		/* More = 0 */
		0x02,		/* 2 entries */
		0x01, 0x03, 0x00, 0x01, 0x04,	/* Proto ISO-DEP -> DH (0x00), power=on */
		0x00, 0x03, 0x00, 0x01, 0x00	/* Tech NFC-A -> DH (0x00), power=on */
	};
	if (nci_komut(fd, rt_cmd, sizeof(rt_cmd), rsp, sizeof(rsp), 600) < 4 || rsp[3] != 0x00) {
		close(fd);
		printf("TAKLIT_HATA|DH yonlendirme basarisiz\n");
		return 1;
	}

	const uint8_t map_cmd[] = { 0x21, 0x00, 0x04, 0x01, 0x04, 0x02, 0x02 }; /* ISO-DEP Listen -> ISO-DEP */
	if (nci_komut(fd, map_cmd, sizeof(map_cmd), rsp, sizeof(rsp), 600) < 4 || rsp[3] != 0x00) {
		close(fd);
		printf("TAKLIT_HATA|Discover map basarisiz\n");
		return 1;
	}

	const uint8_t disc_ce[] = { 0x21, 0x03, 0x03, 0x01, 0x80, 0x01 }; /* NFC-A Passive Listen */
	if (nci_komut(fd, disc_ce, sizeof(disc_ce), rsp, sizeof(rsp), 600) < 4 || rsp[3] != 0x00) {
		close(fd);
		printf("TAKLIT_HATA|Listen kipi baslatilamadi\n");
		return 1;
	}

	struct t4t_hce hce;
	t4t_hce_hazirla(&hce, e.ndef, e.ndef_len);
	char uid_h[32];
	bytes_to_hex(uid, ulen, uid_h, sizeof(uid_h));
	printf("TAKLIT_BASLADI|%s|%s|%d sn\n", e.ad, uid_h, sure_sn);
	fflush(stdout);

	long bitis = mono_ms() + sure_sn * 1000L;
	uint8_t f[KK_NFC_MAX_FRAME];
	while (mono_ms() < bitis && !g_dur) {
		int rem = (int)(bitis - mono_ms());
		int r = nci_al(fd, f, sizeof(f), rem > 250 ? 250 : rem);
		if (r < 3) continue;
		if (((f[0] >> 5) & 7) == 0 && (f[0] & 0x0F) == 0) {
			int pl = f[2];
			if (3 + pl > r) pl = r - 3;
			uint8_t apdu_out[255], tx[KK_NFC_MAX_FRAME];
			int olen = t4t_hce_isle(&hce, f + 3, pl, apdu_out, sizeof(apdu_out));
			if (olen > 0) {
				tx[0] = 0x00; tx[1] = 0x00; tx[2] = (uint8_t)olen;
				memcpy(tx + 3, apdu_out, (size_t)olen);
				nci_gonder(fd, tx, 3 + olen);
			}
		} else if (f[0] == 0x61 && f[1] == 0x05) {
			/* New reader activation: reset APDU selection state */
			hce.app_secili = 0;
			hce.dosya = 0;
		}
	}

	nci_rf_dur(fd);
	close(fd);
	printf("TAKLIT_BITTI|%s|okuma=%d\n", e.ad, hce.okuma_say);
	return 0;
}

/* ---- Tag storage CLI ---- */
static int cmd_liste(void)
{
	DIR *d = opendir(env_or("KK_NFC_TAG_DIR", KK_NFC_TAG_DIR_DEF));
	if (!d) return 0;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		size_t l = strlen(de->d_name);
		if (l <= 4 || strcmp(de->d_name + l - 4, ".nfc") != 0) continue;
		char ad[40];
		snprintf(ad, sizeof(ad), "%.*s", (int)(l - 4), de->d_name);
		struct kk_etiket e;
		if (etiket_yukle(ad, &e) == 0) {
			char uh[32];
			bytes_to_hex(e.uid, e.uid_len, uh, sizeof(uh));
			printf("ETIKET|%s|%s|%s|%s|%s\n", e.ad, e.tip, uh,
			       e.ndef_tip[0] ? e.ndef_tip : "bos",
			       e.ndef_metin[0] ? e.ndef_metin : "-");
		}
	}
	closedir(d);
	return 0;
}

static int cmd_olustur(const char *ad, const char *kip, const char *deger)
{
	if (!guvenli_etiket_ad(ad)) {
		printf("ETIKET_HATA|Gecersiz ad\n");
		return 2;
	}
	struct kk_etiket e;
	memset(&e, 0, sizeof(e));
	snprintf(e.ad, sizeof(e.ad), "%.32s", ad);
	snprintf(e.tip, sizeof(e.tip), "T4T");
	snprintf(e.tek, sizeof(e.tek), "NFC-A");
	/* Deterministic local random-ID prefix 0x08 + name hash */
	uint32_t h = 2166136261u;
	for (const char *p = ad; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
	e.uid[0] = 0x08; e.uid[1] = (uint8_t)(h & 0xFF);
	e.uid[2] = (uint8_t)((h >> 8) & 0xFF); e.uid[3] = (uint8_t)((h >> 16) & 0xFF);
	e.uid_len = 4; e.atqa[0] = 0x04; e.atqa[1] = 0x00; e.sak = 0x20;

	if (!strcmp(kip, "metin"))
		e.ndef_len = ndef_olustur_metin(deger, e.ndef, sizeof(e.ndef));
	else if (!strcmp(kip, "uri"))
		e.ndef_len = ndef_olustur_uri(deger, e.ndef, sizeof(e.ndef));
	else
		return 2;
	if (e.ndef_len <= 0) return 2;
	ndef_coz(e.ndef, e.ndef_len, e.ndef_tip, sizeof(e.ndef_tip),
		 e.ndef_metin, sizeof(e.ndef_metin));
	if (etiket_kaydet(&e) < 0) return 1;
	printf("ETIKET_TAMAM|%s|%s|%s\n", e.ad, e.ndef_tip, e.ndef_metin);
	return 0;
}

static int cmd_sil(const char *ad)
{
	if (!guvenli_etiket_ad(ad)) return 2;
	char yol[256];
	snprintf(yol, sizeof(yol), "%s/%s.nfc", env_or("KK_NFC_TAG_DIR", KK_NFC_TAG_DIR_DEF), ad);
	return unlink(yol) == 0 ? 0 : 1;
}

/* ---- Unit tests (--dene) ---- */
static int dene(void)
{
	int ok = 0, hata = 0;
#define K(c, ad) do { if (c) ok++; else { hata++; fprintf(stderr, "HATA: %s\n", ad); } } while (0)

	/* 1. Safe names */
	K(guvenli_etiket_ad("test-1_kart") == 1, "gecerli etiket adi");
	K(guvenli_etiket_ad("../etc") == 0, "path traversal engeli");
	K(guvenli_etiket_ad("a/b") == 0, "slash engeli");
	K(guvenli_etiket_ad("") == 0, "bos ad engeli");

	/* 2. NDEF Text & URI roundtrip */
	uint8_t nd[240];
	char tip[16], metin[200];
	int nl = ndef_olustur_metin("Merhaba Kara Kutu", nd, sizeof(nd));
	K(nl == 24 && nd[0] == 0xD1 && nd[3] == 'T', "NDEF metin olustur");
	K(ndef_coz(nd, nl, tip, sizeof(tip), metin, sizeof(metin)) == 0 &&
	  !strcmp(tip, "metin") && !strcmp(metin, "Merhaba Kara Kutu"), "NDEF metin coz");

	uint8_t ndu[240];
	int nlu = ndef_olustur_uri("https://example.org/nfc", ndu, sizeof(ndu));
	K(nlu > 6 && ndu[3] == 'U' && ndu[4] == 0x04, "NDEF URI https:// oneki");
	K(ndef_coz(ndu, nlu, tip, sizeof(tip), metin, sizeof(metin)) == 0 &&
	  !strcmp(tip, "uri") && !strcmp(metin, "https://example.org/nfc"), "NDEF URI coz");

	/* 3. Type 2 TLV roundtrip */
	uint8_t tlv[64], nd2[64];
	int tl = t2t_tlv_paketle(nd, nl, tlv, sizeof(tlv));
	K(tl == 28 && tlv[0] == 0x03 && tlv[1] == (uint8_t)nl && tlv[2 + nl] == 0xFE, "T2T TLV paketle");
	int nl2 = t2t_tlv_cikar(tlv, tl, nd2, sizeof(nd2));
	K(nl2 == nl && memcmp(nd, nd2, (size_t)nl) == 0, "T2T TLV cikar");

	/* 4. Type 4 Tag HCE APDU state machine */
	struct t4t_hce hce;
	t4t_hce_hazirla(&hce, nd, nl);
	uint8_t out[256];
	const uint8_t sel_app[] = { 0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01, 0x00 };
	const uint8_t sel_bad[] = { 0x00, 0xA4, 0x04, 0x00, 0x07, 0xA0, 0x00, 0x00, 0x00, 0x03, 0x10, 0x10, 0x00 };
	const uint8_t sel_cc[]  = { 0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x03 };
	const uint8_t rd_cc[]   = { 0x00, 0xB0, 0x00, 0x00, 0x0F };
	const uint8_t sel_nd[]  = { 0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x04 };
	const uint8_t rd_nl[]   = { 0x00, 0xB0, 0x00, 0x00, 0x02 };
	const uint8_t rd_bd[]   = { 0x00, 0xB0, 0x00, 0x02, 0x18 };
	const uint8_t upd_ro[]  = { 0x00, 0xD6, 0x00, 0x00, 0x02, 0x00, 0x00 };

	int r = t4t_hce_isle(&hce, sel_bad, sizeof(sel_bad), out, sizeof(out));
	K(r == 2 && out[0] == 0x6A && out[1] == 0x82, "HCE yabanci AID (EMV) 6A82 red");
	r = t4t_hce_isle(&hce, sel_app, sizeof(sel_app), out, sizeof(out));
	K(r == 2 && out[0] == 0x90 && out[1] == 0x00, "HCE NDEF app SELECT 9000");
	r = t4t_hce_isle(&hce, sel_cc, sizeof(sel_cc), out, sizeof(out));
	K(r == 2 && out[0] == 0x90 && out[1] == 0x00, "HCE CC SELECT 9000");
	r = t4t_hce_isle(&hce, rd_cc, sizeof(rd_cc), out, sizeof(out));
	K(r == 17 && out[14] == 0xFF && out[15] == 0x90 && out[16] == 0x00, "HCE CC READ salt-okunur FF");
	r = t4t_hce_isle(&hce, sel_nd, sizeof(sel_nd), out, sizeof(out));
	K(r == 2 && out[0] == 0x90 && out[1] == 0x00, "HCE NDEF SELECT 9000");
	r = t4t_hce_isle(&hce, rd_nl, sizeof(rd_nl), out, sizeof(out));
	K(r == 4 && out[0] == 0x00 && out[1] == (uint8_t)nl && out[2] == 0x90, "HCE NDEF NLEN");
	r = t4t_hce_isle(&hce, rd_bd, sizeof(rd_bd), out, sizeof(out));
	K(r == nl + 2 && memcmp(out, nd, (size_t)nl) == 0 && out[nl] == 0x90 && hce.okuma_say == 1, "HCE NDEF READ + sayac");
	r = t4t_hce_isle(&hce, upd_ro, sizeof(upd_ro), out, sizeof(out));
	K(r == 2 && out[0] == 0x69 && out[1] == 0x82, "HCE UPDATE BINARY 6982 red");

	/* 5. RF_INTF_ACTIVATED_NTF parse */
	const uint8_t ntf_t2t[] = {
		0x61, 0x05, 0x16,
		0x01, 0x01, 0x02, 0x00, 0xFF, 0x01,
		0x0C, 0x44, 0x00, 0x07, 0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x01, 0x00,
		0x00, 0x00, 0x00
	};
	struct kk_etiket ep;
	uint8_t pr = 0;
	rf_ntf_coz(ntf_t2t, sizeof(ntf_t2t), &ep, &pr);
	K(pr == 0x02 && !strcmp(ep.tip, "T2T") && !strcmp(ep.tek, "NFC-A") &&
	  ep.uid_len == 7 && ep.uid[0] == 0x04 && ep.uid[6] == 0x66 && ep.atqa[0] == 0x44, "RF_INTF_ACTIVATED_NTF T2T coz");

	/* 6. Tag file roundtrip in temp dir */
	char td[] = "/tmp/kk-nfc-dene-XXXXXX";
	if (mkdtemp(td)) {
		setenv("KK_NFC_TAG_DIR", td, 1);
		K(cmd_olustur("ornek-1", "metin", "Test Etiket") == 0, "etiket olustur");
		struct kk_etiket el;
		K(etiket_yukle("ornek-1", &el) == 0 && !strcmp(el.ndef_metin, "Test Etiket") && el.uid[0] == 0x08, "etiket yukle");
		K(cmd_sil("ornek-1") == 0, "etiket sil");
		K(etiket_yukle("ornek-1", &el) < 0, "silinen etiket yok");
		rmdir(td);
	}

	printf("KK-NFC DENE: %d/%d gecti (hata=%d)\n", ok, ok + hata, hata);
	return hata ? 1 : 0;
}

int main(int argc, char **argv)
{
	signal(SIGINT, sig_yakala);
	signal(SIGTERM, sig_yakala);

	if (argc < 2) {
		fprintf(stderr, "kullanim: kk-nfc ac|kapat|durum|oku [sn] [--kaydet ad]|yaz <metin|uri|dosya> <deger> [sn]|taklit <ad> [sn]|liste|olustur <ad> <metin|uri> <deger>|sil <ad>|--dene\n");
		return 2;
	}
	if (!strcmp(argv[1], "--dene")) return dene();
	if (!strcmp(argv[1], "ac")) return cmd_ac();
	if (!strcmp(argv[1], "kapat")) return cmd_kapat();
	if (!strcmp(argv[1], "durum")) return cmd_durum();
	if (!strcmp(argv[1], "liste")) return cmd_liste();
	if (!strcmp(argv[1], "oku")) {
		int sn = 10;
		const char *kay = NULL;
		for (int i = 2; i < argc; i++) {
			if (!strcmp(argv[i], "--kaydet") && i + 1 < argc) kay = argv[++i];
			else sn = parse_int_simple(argv[i], 10);
		}
		return cmd_oku(sn, kay);
	}
	if (!strcmp(argv[1], "yaz") && argc >= 4) {
		int sn = argc >= 5 ? parse_int_simple(argv[4], 12) : 12;
		return cmd_yaz(argv[2], argv[3], sn);
	}
	if (!strcmp(argv[1], "taklit") && argc >= 3) {
		int sn = argc >= 4 ? parse_int_simple(argv[3], 20) : 20;
		return cmd_taklit(argv[2], sn);
	}
	if (!strcmp(argv[1], "olustur") && argc >= 5)
		return cmd_olustur(argv[2], argv[3], argv[4]);
	if (!strcmp(argv[1], "sil") && argc >= 3)
		return cmd_sil(argv[2]);
	return 2;
}
