/* kk-nl80211 (G122/G123/G134/G135): kucuk nl80211 P2P_DEVICE + ROC + E1b Probe Response istemcisi.
 * Kimlik verisi basmaz (MAC/SSID/es adi yok). strtol/strtoull kullanmaz (GLIBC <= 2.36 guvenli).
 * Kullanim:
 *   kk-nl80211 phy | info
 *   kk-nl80211 p2p-add <phy> | p2p-del <wdev> | p2p-start <wdev> | p2p-stop <wdev>
 *   kk-nl80211 roc <wdev> <freq_mhz> <dur_ms> [bekle_ms]
 *   kk-nl80211 roc-cancel <wdev> <cookie>
 *   kk-nl80211 roc-iptal-test <wdev> <freq_mhz> <dur_ms>
 *   kk-nl80211 roc-dongu <phy> <tur> <dur_ms> <bekle_ms>
 *   kk-nl80211 vap-dongu <phy> <N>
 *   kk-nl80211 reg <wdev:ID|if:IDX> <tip-hex> [esle-hex]
 *   kk-nl80211 loop <phy> <N> <ifindex>
 *   kk-nl80211 dinle <wdev:ID|if:IDX> <sure_sn>
 *   kk-nl80211 e1b-test <phy> [freq_mhz] [dur_ms]
 *   kk-nl80211 e1b-dinle <phy> <tur> <dur_ms> <bekle_ms>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <linux/netlink.h>
#include <linux/genetlink.h>
#include <linux/nl80211.h>
#include "kk_p2p_e1b.h"

static int fd, fam;
static unsigned seq = 1;

static unsigned long long parse_u64(const char *s)
{
	unsigned long long v = 0;
	while (s && *s >= '0' && *s <= '9') {
		v = v * 10 + (unsigned long long)(*s - '0');
		s++;
	}
	return v;
}
static unsigned long parse_hex(const char *s)
{
	unsigned long v = 0;
	while (s && *s) {
		char c = *s++;
		unsigned d;
		if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
		else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
		else break;
		v = (v << 4) | d;
	}
	return v;
}

struct buf { char b[4096]; int n; };

static void put(struct buf *m, int type, const void *d, int dl)
{
	struct nlattr *a = (struct nlattr *)(m->b + m->n);
	a->nla_type = type; a->nla_len = NLA_HDRLEN + dl;
	if (dl) memcpy((char *)a + NLA_HDRLEN, d, dl);
	m->n += NLA_ALIGN(a->nla_len);
}
static void put32(struct buf *m, int t, unsigned v) { put(m, t, &v, 4); }
static void put64(struct buf *m, int t, unsigned long long v) { put(m, t, &v, 8); }
static void put16(struct buf *m, int t, unsigned short v) { put(m, t, &v, 2); }
static void putstr(struct buf *m, int t, const char *s) { put(m, t, s, (int)strlen(s) + 1); }

typedef void (*cbfn)(struct nlattr *attrs, int len, void *ctx);

static int req(int fid, int cmd, int flags, struct buf *a, cbfn cb, void *ctx)
{
	char out[8192];
	struct nlmsghdr *h = (struct nlmsghdr *)out;
	struct genlmsghdr *g = (struct genlmsghdr *)(out + NLMSG_HDRLEN);
	int len = NLMSG_HDRLEN + GENL_HDRLEN, rc = 0, done = 0;
	unsigned myseq = seq++;
	memset(out, 0, sizeof(out));
	g->cmd = cmd; g->version = 1;
	if (a && a->n) { memcpy(out + len, a->b, a->n); len += a->n; }
	h->nlmsg_len = len; h->nlmsg_type = fid; h->nlmsg_flags = NLM_F_REQUEST | flags; h->nlmsg_seq = myseq;
	if (send(fd, out, len, 0) < 0) return -errno;
	while (!done) {
		char in[32768];
		int r = recv(fd, in, sizeof(in), 0);
		struct nlmsghdr *m;
		if (r < 0) return -errno;
		for (m = (struct nlmsghdr *)in; NLMSG_OK(m, r); m = NLMSG_NEXT(m, r)) {
			if (m->nlmsg_seq != myseq) continue;
			if (m->nlmsg_type == NLMSG_ERROR) {
				rc = ((struct nlmsgerr *)NLMSG_DATA(m))->error; done = 1; break;
			} else if (m->nlmsg_type == NLMSG_DONE) { done = 1; break; }
			else if (cb)
				cb((struct nlattr *)((char *)NLMSG_DATA(m) + GENL_HDRLEN),
				   m->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN, ctx);
			if (!(flags & NLM_F_DUMP) && !(flags & NLM_F_ACK)) done = 1;
		}
	}
	return rc;
}

#define NLA_FOR(a, rem, first, total) for (a = first, rem = total; rem >= (int)sizeof(*a) && a->nla_len >= sizeof(*a) && a->nla_len <= rem; rem -= NLA_ALIGN(a->nla_len), a = (struct nlattr *)((char *)a + NLA_ALIGN(a->nla_len)))
#define ADATA(a) ((char *)(a) + NLA_HDRLEN)
#define ALEN(a) ((int)(a)->nla_len - NLA_HDRLEN)

struct gctx { int fam; int mlme_grp; };
static void famcb(struct nlattr *at, int len, void *ctx)
{
	struct gctx *g = ctx; struct nlattr *a, *b, *c; int rem, r2, r3;
	NLA_FOR(a, rem, at, len) {
		int t = a->nla_type & 0x7fff;
		if (t == CTRL_ATTR_FAMILY_ID) g->fam = *(unsigned short *)ADATA(a);
		else if (t == CTRL_ATTR_MCAST_GROUPS) {
			NLA_FOR(b, r2, (struct nlattr *)ADATA(a), ALEN(a)) {
				const char *nm = NULL; int id = 0;
				NLA_FOR(c, r3, (struct nlattr *)ADATA(b), ALEN(b)) {
					int ct = c->nla_type & 0x7fff;
					if (ct == CTRL_ATTR_MCAST_GRP_NAME) nm = ADATA(c);
					else if (ct == CTRL_ATTR_MCAST_GRP_ID) id = *(int *)ADATA(c);
				}
				if (nm && !strcmp(nm, "mlme")) g->mlme_grp = id;
			}
		}
	}
}

struct pctx { int phy[16]; int n; int info; };
static const char *cmdname(unsigned c)
{
	switch (c) {
	case NL80211_CMD_NEW_INTERFACE: return "NEW_INTERFACE";
	case NL80211_CMD_DEL_INTERFACE: return "DEL_INTERFACE";
	case NL80211_CMD_START_P2P_DEVICE: return "START_P2P_DEVICE";
	case NL80211_CMD_STOP_P2P_DEVICE: return "STOP_P2P_DEVICE";
	case NL80211_CMD_REMAIN_ON_CHANNEL: return "REMAIN_ON_CHANNEL";
	case NL80211_CMD_CANCEL_REMAIN_ON_CHANNEL: return "CANCEL_REMAIN_ON_CHANNEL";
	case NL80211_CMD_REGISTER_FRAME: return "REGISTER_FRAME";
	case NL80211_CMD_FRAME: return "FRAME";
	}
	return NULL;
}
static void phycb(struct nlattr *at, int len, void *ctx)
{
	struct pctx *c = ctx; struct nlattr *a, *b, *d; int rem, r2, r3, phy = -1, seen = 0;
	NLA_FOR(a, rem, at, len) if ((a->nla_type & 0x7fff) == NL80211_ATTR_WIPHY) phy = *(unsigned *)ADATA(a);
	for (seen = 0; seen < c->n; seen++) if (c->phy[seen] == phy) break;
	if (seen == c->n && c->n < 16) c->phy[c->n++] = phy;
	if (!c->info) return;
	NLA_FOR(a, rem, at, len) {
		int t = a->nla_type & 0x7fff;
		if (t == NL80211_ATTR_SUPPORTED_IFTYPES) {
			printf("iftypes:"); NLA_FOR(b, r2, (struct nlattr *)ADATA(a), ALEN(a)) printf(" %d", b->nla_type & 0x7fff); printf("\n");
		} else if (t == NL80211_ATTR_RX_FRAME_TYPES || t == NL80211_ATTR_TX_FRAME_TYPES) {
			NLA_FOR(b, r2, (struct nlattr *)ADATA(a), ALEN(a)) {
				printf("%s[%d]:", t == NL80211_ATTR_RX_FRAME_TYPES ? "rx" : "tx", b->nla_type & 0x7fff);
				NLA_FOR(d, r3, (struct nlattr *)ADATA(b), ALEN(b))
					if ((d->nla_type & 0x7fff) == NL80211_ATTR_FRAME_TYPE) printf(" 0x%04x", *(unsigned short *)ADATA(d));
				printf("\n");
			}
		} else if (t == NL80211_ATTR_SUPPORTED_COMMANDS) {
			NLA_FOR(b, r2, (struct nlattr *)ADATA(a), ALEN(a)) { const char *n = cmdname(*(unsigned *)ADATA(b)); if (n) printf("cmd: %s\n", n); }
		} else if (t == NL80211_ATTR_INTERFACE_COMBINATIONS) {
			int n = 0; NLA_FOR(b, r2, (struct nlattr *)ADATA(a), ALEN(a)) n++; printf("combinations: %d\n", n);
		} else if (t == NL80211_ATTR_MAX_REMAIN_ON_CHANNEL_DURATION) {
			printf("max_roc_ms: %u\n", *(unsigned *)ADATA(a));
		}
	}
}
static int dump_phy(struct pctx *c)
{
	struct buf m = { .n = 0 };
	put(&m, NL80211_ATTR_SPLIT_WIPHY_DUMP, NULL, 0);
	return req(fam, NL80211_CMD_GET_WIPHY, NLM_F_DUMP, &m, phycb, c);
}

struct wctx { int set; unsigned long long val; int mac_set; unsigned char mac[6]; };
static void wdevcb(struct nlattr *at, int len, void *ctx)
{
	struct wctx *w = ctx; struct nlattr *a; int rem;
	NLA_FOR(a, rem, at, len) {
		int t = a->nla_type & 0x7fff;
		if (t == NL80211_ATTR_WDEV) { w->val = *(unsigned long long *)ADATA(a); w->set = 1; }
		else if (t == NL80211_ATTR_MAC && ALEN(a) == 6) { memcpy(w->mac, ADATA(a), 6); w->mac_set = 1; }
	}
}
static void cookiecb(struct nlattr *at, int len, void *ctx)
{
	struct wctx *w = ctx; struct nlattr *a; int rem;
	NLA_FOR(a, rem, at, len) if ((a->nla_type & 0x7fff) == NL80211_ATTR_COOKIE) { w->val = *(unsigned long long *)ADATA(a); w->set = 1; }
}

static int p2p_add_mac(int phy, unsigned long long *wdev, unsigned char mac[6])
{
	struct buf m = { .n = 0 }; struct wctx w = { 0 }; int rc;
	put32(&m, NL80211_ATTR_WIPHY, (unsigned)phy); putstr(&m, NL80211_ATTR_IFNAME, "p2pdev"); put32(&m, NL80211_ATTR_IFTYPE, NL80211_IFTYPE_P2P_DEVICE);
	rc = req(fam, NL80211_CMD_NEW_INTERFACE, NLM_F_ACK, &m, wdevcb, &w);
	if (rc == 0 && !w.set) return -EPROTO;
	*wdev = w.val;
	if (mac && w.mac_set) memcpy(mac, w.mac, 6);
	if (rc == 0 && mac && !w.mac_set) {
		struct buf m2 = { .n = 0 }; struct wctx w2 = { 0 };
		put64(&m2, NL80211_ATTR_WDEV, w.val);
		if (req(fam, NL80211_CMD_GET_INTERFACE, NLM_F_ACK, &m2, wdevcb, &w2) == 0 && w2.mac_set)
			memcpy(mac, w2.mac, 6);
	}
	return rc;
}
static int p2p_add(int phy, unsigned long long *wdev) { return p2p_add_mac(phy, wdev, NULL); }
static int p2p_del(unsigned long long wdev)
{
	struct buf m = { .n = 0 }; put64(&m, NL80211_ATTR_WDEV, wdev);
	return req(fam, NL80211_CMD_DEL_INTERFACE, NLM_F_ACK, &m, NULL, NULL);
}
static int p2p_start(unsigned long long wdev)
{
	struct buf m = { .n = 0 }; put64(&m, NL80211_ATTR_WDEV, wdev);
	return req(fam, NL80211_CMD_START_P2P_DEVICE, NLM_F_ACK, &m, NULL, NULL);
}
static int p2p_stop(unsigned long long wdev)
{
	struct buf m = { .n = 0 }; put64(&m, NL80211_ATTR_WDEV, wdev);
	return req(fam, NL80211_CMD_STOP_P2P_DEVICE, NLM_F_ACK, &m, NULL, NULL);
}
static int roc_req(unsigned long long wdev, unsigned freq, unsigned dur, unsigned long long *cookie)
{
	struct buf m = { .n = 0 }; struct wctx w = { 0 }; int rc;
	put64(&m, NL80211_ATTR_WDEV, wdev); put32(&m, NL80211_ATTR_WIPHY_FREQ, freq); put32(&m, NL80211_ATTR_DURATION, dur);
	rc = req(fam, NL80211_CMD_REMAIN_ON_CHANNEL, NLM_F_ACK, &m, cookiecb, &w);
	if (cookie) *cookie = w.set ? w.val : 0;
	return rc;
}
static int roc_cancel(unsigned long long wdev, unsigned long long cookie)
{
	struct buf m = { .n = 0 };
	put64(&m, NL80211_ATTR_WDEV, wdev); put64(&m, NL80211_ATTR_COOKIE, cookie);
	return req(fam, NL80211_CMD_CANCEL_REMAIN_ON_CHANNEL, NLM_F_ACK, &m, NULL, NULL);
}
static int reg(int use_wdev, unsigned long long wdev, int ifidx, unsigned short type, const unsigned char *match, int ml)
{
	struct buf m = { .n = 0 };
	if (use_wdev) put64(&m, NL80211_ATTR_WDEV, wdev); else put32(&m, NL80211_ATTR_IFINDEX, (unsigned)ifidx);
	put16(&m, NL80211_ATTR_FRAME_TYPE, type); put(&m, NL80211_ATTR_FRAME_MATCH, match, ml);
	return req(fam, NL80211_CMD_REGISTER_FRAME, NLM_F_ACK, &m, NULL, NULL);
}
static int frame_tx(unsigned long long wdev, unsigned freq, const unsigned char *frm, int flen)
{
	struct buf m = { .n = 0 }; struct wctx w = { 0 };
	put64(&m, NL80211_ATTR_WDEV, wdev);
	put32(&m, NL80211_ATTR_WIPHY_FREQ, freq);
	put(&m, NL80211_ATTR_FRAME, frm, flen);
	put(&m, NL80211_ATTR_DONT_WAIT_FOR_ACK, NULL, 0);
	return req(fam, NL80211_CMD_FRAME, NLM_F_ACK, &m, cookiecb, &w);
}

static unsigned char freq_to_ch(unsigned freq)
{
	if (freq == 2412) return 1;
	if (freq == 2437) return 6;
	if (freq == 2462) return 11;
	return 0;
}

static int prbrsp_olustur(unsigned char *out, int max_len, const unsigned char da[6], const unsigned char mac[6], unsigned char ch)
{
	static const unsigned char rates[8] = { 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };
	unsigned char ie[496];
	unsigned iel = kk_p2p_e1b_ie_uret(ie, sizeof(ie), mac, ch);
	int o = 0;

	if (!iel || max_len < (int)(24 + 12 + 9 + 10 + 3 + iel))
		return 0;
	memset(out, 0, 36);
	out[0] = 0x50; out[1] = 0x00;
	memcpy(out + 4, da, 6);
	memcpy(out + 10, mac, 6);
	memcpy(out + 16, mac, 6);
	out[24 + 8] = 100; out[24 + 10] = 0x01; out[24 + 11] = 0x04;
	o = 36;
	out[o++] = 0x00; out[o++] = 7; memcpy(out + o, "DIRECT-", 7); o += 7;
	out[o++] = 0x01; out[o++] = 8; memcpy(out + o, rates, 8); o += 8;
	out[o++] = 0x03; out[o++] = 1; out[o++] = ch;
	memcpy(out + o, ie, iel); o += (int)iel;
	return o;
}

static long long now_ms(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return (long long)tv.tv_sec * 1000LL + tv.tv_usec / 1000LL;
}

static void ie_yaz(const unsigned char *p, int n)
{
	int i = 0;
	while (i + 2 <= n) {
		int id = p[i], l = p[i + 1];
		if (i + 2 + l > n) { printf(" kesik"); break; }
		if (id == 0xdd && l >= 4) printf(" dd:%02x%02x%02x-%02x/%d", p[i + 2], p[i + 3], p[i + 4], p[i + 5], l);
		else printf(" %d/%d", id, l);
		i += 2 + l;
	}
}
static int n_cer;
static void cercb(struct nlattr *at, int len)
{
	struct nlattr *a; int rem, frq = 0, sig = 0, fl = 0; const unsigned char *f = NULL; struct timeval t;
	NLA_FOR(a, rem, at, len) {
		int tp = a->nla_type & 0x7fff;
		if (tp == NL80211_ATTR_FRAME) { f = (const unsigned char *)ADATA(a); fl = ALEN(a); }
		else if (tp == NL80211_ATTR_WIPHY_FREQ) frq = *(int *)ADATA(a);
		else if (tp == NL80211_ATTR_RX_SIGNAL_DBM) sig = *(int *)ADATA(a);
	}
	if (!f || fl < 24) return;
	gettimeofday(&t, NULL); n_cer++;
	printf("%ld tur=%d alt=%d frek=%d sinyal=%d boy=%d", (long)t.tv_sec, (f[0] >> 2) & 3, (f[0] >> 4) & 15, frq, sig, fl);
	if (((f[0] >> 4) & 15) == 4) { printf(" ie:"); ie_yaz(f + 24, fl - 24); }
	else if (((f[0] >> 4) & 15) == 13 && fl >= 26) {
		printf(" kat=%d eylem=%d", f[24], f[25]);
		if (f[24] == 4 && f[25] == 9 && fl >= 31) {
			printf(" oui=%02x%02x%02x-%02x alt=%d", f[26], f[27], f[28], f[29], f[30]);
			if (fl > 32) { printf(" ie:"); ie_yaz(f + 32, fl - 32); }
		}
	}
	printf("\n"); fflush(stdout);
}

static int bekle_roc_olay(unsigned long long cookie, int max_ms, int *ready_n, int *exp_n, int *frm_n)
{
	long long bit = now_ms() + max_ms;
	struct timeval tv = { 0, 200000 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	while (now_ms() < bit) {
		char in[32768]; int r = recv(fd, in, sizeof(in), 0); struct nlmsghdr *m;
		if (r <= 0) continue;
		for (m = (struct nlmsghdr *)in; NLMSG_OK(m, r); m = NLMSG_NEXT(m, r)) {
			struct genlmsghdr *g; struct nlattr *at, *a; int alen, rem; unsigned long long ck = 0;
			if (m->nlmsg_type != fam) continue;
			g = (struct genlmsghdr *)NLMSG_DATA(m);
			at = (struct nlattr *)((char *)NLMSG_DATA(m) + GENL_HDRLEN);
			alen = m->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;
			if (g->cmd == NL80211_CMD_FRAME) {
				if (frm_n) (*frm_n)++;
				continue;
			}
			NLA_FOR(a, rem, at, alen)
				if ((a->nla_type & 0x7fff) == NL80211_ATTR_COOKIE) ck = *(unsigned long long *)ADATA(a);
			if (g->cmd == NL80211_CMD_REMAIN_ON_CHANNEL && (!cookie || ck == cookie)) {
				if (ready_n) (*ready_n)++;
			} else if (g->cmd == NL80211_CMD_CANCEL_REMAIN_ON_CHANNEL && (!cookie || ck == cookie)) {
				if (exp_n) (*exp_n)++;
				return 1;
			}
		}
	}
	return 0;
}

/* Gelen ilk P2P Probe Request'in kaynak adresini yalniz bellege alir (ekrana basmaz) */
static int bekle_p2p_prbreq(int max_ms, unsigned char sa_out[6], int *rx_n)
{
	long long bit = now_ms() + max_ms;
	struct timeval tv = { 0, 100000 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	while (now_ms() < bit) {
		char in[32768]; int r = recv(fd, in, sizeof(in), 0); struct nlmsghdr *m;
		if (r <= 0) continue;
		for (m = (struct nlmsghdr *)in; NLMSG_OK(m, r); m = NLMSG_NEXT(m, r)) {
			struct genlmsghdr *g; struct nlattr *at, *a; int alen, rem;
			if (m->nlmsg_type != fam) continue;
			g = (struct genlmsghdr *)NLMSG_DATA(m);
			if (g->cmd != NL80211_CMD_FRAME) continue;
			at = (struct nlattr *)((char *)NLMSG_DATA(m) + GENL_HDRLEN);
			alen = m->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;
			NLA_FOR(a, rem, at, alen) {
				if ((a->nla_type & 0x7fff) == NL80211_ATTR_FRAME) {
					const unsigned char *f = (const unsigned char *)ADATA(a);
					int fl = ALEN(a);
					if (kk_p2p_e1b_prbreq_p2p_var(f, (unsigned)fl)) {
						if (rx_n) (*rx_n)++;
						memcpy(sa_out, f + 10, 6);
						return 1;
					}
				}
			}
		}
	}
	return 0;
}

/* ROC aktifken gelen P2P ProbeReq'lere otomatik ProbeRsp gonderir (saniyede <= 10 cekirdek sinirinda) */
static void e1b_roc_dinle_yanitla(unsigned long long wdev, unsigned freq, unsigned long long cookie,
				  const unsigned char mymac[6], int max_ms,
				  int *exp_n, int *prbreq_n, int *tx_ok, int *tx_err)
{
	long long bit = now_ms() + max_ms;
	struct timeval tv = { 0, 100000 };
	unsigned char ch = freq_to_ch(freq);
	unsigned char rsp[512];
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	while (now_ms() < bit) {
		char in[32768]; int r = recv(fd, in, sizeof(in), 0); struct nlmsghdr *m;
		if (r <= 0) continue;
		for (m = (struct nlmsghdr *)in; NLMSG_OK(m, r); m = NLMSG_NEXT(m, r)) {
			struct genlmsghdr *g; struct nlattr *at, *a; int alen, rem; unsigned long long ck = 0;
			if (m->nlmsg_type != fam) continue;
			g = (struct genlmsghdr *)NLMSG_DATA(m);
			at = (struct nlattr *)((char *)NLMSG_DATA(m) + GENL_HDRLEN);
			alen = m->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;
			if (g->cmd == NL80211_CMD_FRAME) {
				const unsigned char *f = NULL; int fl = 0;
				NLA_FOR(a, rem, at, alen)
					if ((a->nla_type & 0x7fff) == NL80211_ATTR_FRAME) { f = (const unsigned char *)ADATA(a); fl = ALEN(a); }
				if (f && kk_p2p_e1b_prbreq_p2p_var(f, (unsigned)fl) && !(f[10] & 1)) {
					int rlen = prbrsp_olustur(rsp, sizeof(rsp), f + 10, mymac, ch);
					if (prbreq_n) (*prbreq_n)++;
					if (rlen > 0) {
						int trc = frame_tx(wdev, freq, rsp, rlen);
						if (trc == 0) { if (tx_ok) (*tx_ok)++; }
						else { if (tx_err) (*tx_err)++; }
					}
				}
				continue;
			}
			NLA_FOR(a, rem, at, alen)
				if ((a->nla_type & 0x7fff) == NL80211_ATTR_COOKIE) ck = *(unsigned long long *)ADATA(a);
			if (g->cmd == NL80211_CMD_CANCEL_REMAIN_ON_CHANNEL && (!cookie || ck == cookie)) {
				if (exp_n) (*exp_n)++;
				return;
			}
		}
	}
}

static void dinle(int use_wdev, unsigned long long id, int sure)
{
	unsigned char p2p[5] = { 0x04, 0x09, 0x50, 0x6f, 0x9a }, gas[2] = { 0x04, 0x0a }, ven[1] = { 0x7f };
	struct timeval tv = { 1, 0 }, t0, t;
	printf("reg probereq rc=%d\n", reg(use_wdev, id, (int)id, 0x0040, (unsigned char *)"", 0));
	printf("reg action-p2p rc=%d\n", reg(use_wdev, id, (int)id, 0x00d0, p2p, 5));
	printf("reg action-gas rc=%d\n", reg(use_wdev, id, (int)id, 0x00d0, gas, 2));
	printf("reg action-satici rc=%d\n", reg(use_wdev, id, (int)id, 0x00d0, ven, 1));
	fflush(stdout);
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	gettimeofday(&t0, NULL);
	for (;;) {
		char in[32768]; int r; struct nlmsghdr *m;
		gettimeofday(&t, NULL);
		if (t.tv_sec - t0.tv_sec >= sure) break;
		r = recv(fd, in, sizeof(in), 0);
		if (r <= 0) continue;
		for (m = (struct nlmsghdr *)in; NLMSG_OK(m, r); m = NLMSG_NEXT(m, r)) {
			struct genlmsghdr *g = (struct genlmsghdr *)NLMSG_DATA(m);
			if (m->nlmsg_type == fam && g->cmd == NL80211_CMD_FRAME)
				cercb((struct nlattr *)((char *)NLMSG_DATA(m) + GENL_HDRLEN), m->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN);
		}
	}
	printf("OZET cerceve=%d sure=%d\n", n_cer, sure);
}

int main(int argc, char **argv)
{
	struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
	struct buf m = { .n = 0 }; struct pctx pc = { .n = 0 }; struct gctx gc = { 0 };
	struct timeval tv = { 10, 0 };
	if (argc < 2) return 64;
	fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_GENERIC);
	if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof(sa))) { perror("netlink"); return 1; }
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	putstr(&m, CTRL_ATTR_FAMILY_NAME, "nl80211");
	if (req(GENL_ID_CTRL, CTRL_CMD_GETFAMILY, NLM_F_ACK, &m, famcb, &gc) || !gc.fam) { printf("nl80211 ailesi yok\n"); return 2; }
	fam = gc.fam;
	if (gc.mlme_grp > 0)
		setsockopt(fd, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP, &gc.mlme_grp, sizeof(gc.mlme_grp));

	if (!strcmp(argv[1], "phy") || !strcmp(argv[1], "info")) {
		int rc; pc.info = argv[1][0] == 'i';
		rc = dump_phy(&pc); for (int i = 0; i < pc.n; i++) printf("phy=%d\n", pc.phy[i]);
		printf("dump rc=%d\n", rc); return rc != 0;
	} else if (!strcmp(argv[1], "p2p-add") && argc > 2) {
		unsigned long long w = 0; int rc = p2p_add((int)parse_u64(argv[2]), &w);
		printf("p2p-add rc=%d wdev=%llu\n", rc, w); return rc != 0;
	} else if (!strcmp(argv[1], "p2p-del") && argc > 2) {
		int rc = p2p_del(parse_u64(argv[2])); printf("p2p-del rc=%d\n", rc); return rc != 0;
	} else if (!strcmp(argv[1], "p2p-start") && argc > 2) {
		int rc = p2p_start(parse_u64(argv[2])); printf("p2p-start rc=%d\n", rc); return rc != 0;
	} else if (!strcmp(argv[1], "p2p-stop") && argc > 2) {
		int rc = p2p_stop(parse_u64(argv[2])); printf("p2p-stop rc=%d\n", rc); return rc != 0;
	} else if (!strcmp(argv[1], "roc") && argc > 4) {
		unsigned long long w = parse_u64(argv[2]), ck = 0;
		unsigned freq = (unsigned)parse_u64(argv[3]), dur = (unsigned)parse_u64(argv[4]);
		int bms = argc > 5 ? (int)parse_u64(argv[5]) : 2500;
		int rc = roc_req(w, freq, dur, &ck), rdy = 0, ex = 0, fm = 0;
		if (rc == 0 && bms > 0) bekle_roc_olay(ck, bms, &rdy, &ex, &fm);
		printf("roc rc=%d freq=%u dur=%u cookie=%llu ready=%d expired=%d frame=%d\n", rc, freq, dur, ck, rdy, ex, fm);
		return rc != 0;
	} else if (!strcmp(argv[1], "roc-cancel") && argc > 3) {
		int rc = roc_cancel(parse_u64(argv[2]), parse_u64(argv[3]));
		printf("roc-cancel rc=%d\n", rc); return rc != 0;
	} else if (!strcmp(argv[1], "roc-iptal-test") && argc > 4) {
		unsigned long long w = parse_u64(argv[2]), ck = 0;
		unsigned freq = (unsigned)parse_u64(argv[3]), dur = (unsigned)parse_u64(argv[4]);
		int rc = roc_req(w, freq, dur, &ck), crc = -1, rdy = 0, ex = 0, fm = 0;
		if (rc == 0) {
			usleep(50000);
			crc = roc_cancel(w, ck);
			bekle_roc_olay(ck, 1500, &rdy, &ex, &fm);
		}
		printf("roc-iptal-test roc_rc=%d cancel_rc=%d cookie=%llu ready=%d expired=%d frame=%d\n", rc, crc, ck, rdy, ex, fm);
		return rc != 0 || crc != 0;
	} else if (!strcmp(argv[1], "vap-dongu") && argc > 3) {
		int phy = (int)parse_u64(argv[2]), n = (int)parse_u64(argv[3]), ok = 0, fail = 0;
		for (int i = 0; i < n; i++) {
			unsigned long long w = 0;
			if (p2p_add(phy, &w) == 0 && p2p_start(w) == 0 && p2p_stop(w) == 0 && p2p_del(w) == 0) ok++;
			else { fail++; if (w) { p2p_stop(w); p2p_del(w); } }
		}
		printf("vap-dongu n=%d ok=%d fail=%d\n", n, ok, fail);
		return fail != 0;
	} else if (!strcmp(argv[1], "roc-dongu") && argc > 5) {
		static const unsigned frq[3] = { 2412, 2437, 2462 };
		int phy = (int)parse_u64(argv[2]), tur = (int)parse_u64(argv[3]);
		unsigned dur = (unsigned)parse_u64(argv[4]), bkl = (unsigned)parse_u64(argv[5]);
		unsigned long long w = 0; int rc, ok = 0, exp_tot = 0, frm_tot = 0, fail = 0;
		unsigned char act[1] = { 0x04 };
		rc = p2p_add(phy, &w);
		if (rc) { printf("roc-dongu p2p-add rc=%d\n", rc); return 1; }
		reg(1, w, 0, 0x0040, (unsigned char *)"", 0);
		reg(1, w, 0, 0x00d0, act, 1);
		rc = p2p_start(w);
		if (rc) { printf("roc-dongu p2p-start rc=%d\n", rc); p2p_del(w); return 1; }
		for (int i = 0; i < tur; i++) {
			unsigned long long ck = 0; int rdy = 0, ex = 0, fm = 0;
			rc = roc_req(w, frq[i % 3], dur, &ck);
			if (rc == 0) {
				bekle_roc_olay(ck, (int)dur + 1500, &rdy, &ex, &fm);
				ok++; exp_tot += ex; frm_tot += fm;
			} else {
				fail++;
			}
			if (bkl) usleep(bkl * 1000u);
		}
		p2p_stop(w); p2p_del(w);
		printf("roc-dongu tur=%d ok=%d expired=%d frame=%d fail=%d\n", tur, ok, exp_tot, frm_tot, fail);
		return fail != 0 || exp_tot == 0;
	} else if (!strcmp(argv[1], "e1b-test") && argc > 2) {
		/* G135 E1b QEMU/cihaz dogrulama: negatifler + gercek ProbeReq -> ProbeRsp 10 OK + 2 -EBUSY + Action RED */
		int phy = (int)parse_u64(argv[2]);
		unsigned freq = argc > 3 ? (unsigned)parse_u64(argv[3]) : 2437u;
		unsigned dur = argc > 4 ? (unsigned)parse_u64(argv[4]) : 444u;
		unsigned char ch = freq_to_ch(freq);
		unsigned long long w = 0, ck = 0;
		unsigned char mymac[6] = { 0 }, peer[6] = { 0 };
		unsigned char fake_peer[6] = { 0x02, 0x4b, 0x4b, 0x5a, 0x00, 0xfe };
		unsigned char rsp[512], act[40];
		int rc, flen, rx_n = 0, ok_n = 0, busy_n = 0, err_n = 0;
		int rc_noroc, rc_unseen, rc_badname, rc_action;

		rc = p2p_add_mac(phy, &w, mymac);
		if (rc) { printf("e1b-test p2p-add rc=%d\n", rc); return 1; }
		reg(1, w, 0, 0x0040, (unsigned char *)"", 0);
		rc = p2p_start(w);
		if (rc) { printf("e1b-test p2p-start rc=%d\n", rc); p2p_del(w); return 1; }

		/* 1. ROC yokken ProbeRsp -> RED (-EBUSY) */
		flen = prbrsp_olustur(rsp, sizeof(rsp), fake_peer, mymac, ch);
		rc_noroc = frame_tx(w, freq, rsp, flen);

		/* 2. ROC baslat (QEMU'da dur=444 SCAN_COMP bekletir ve sahte P2P ProbeReq gonderir) */
		rc = roc_req(w, freq, dur, &ck);
		if (rc) { printf("e1b-test roc rc=%d\n", rc); p2p_stop(w); p2p_del(w); return 1; }

		/* 3. Gorulmemis es -> RED (-EINVAL) */
		rc_unseen = frame_tx(w, freq, rsp, flen);

		/* 4. Public Action P2P -> RED (-EOPNOTSUPP, cfg80211 mgmt_stypes + WAL) */
		memset(act, 0, sizeof(act));
		act[0] = 0xd0; memcpy(act + 4, fake_peer, 6); memcpy(act + 10, mymac, 6); memcpy(act + 16, mymac, 6);
		act[24] = 4; act[25] = 9; act[26] = 0x50; act[27] = 0x6f; act[28] = 0x9a; act[29] = 0x09;
		rc_action = frame_tx(w, freq, act, 30);

		/* 5. Gelen P2P ProbeReq bekle */
		if (bekle_p2p_prbreq(1500, peer, &rx_n)) {
			/* 5a. Yanlis aygit adi -> RED (-EINVAL) */
			flen = prbrsp_olustur(rsp, sizeof(rsp), peer, mymac, ch);
			for (int i = 36; i + 9 <= flen; i++)
				if (!memcmp(rsp + i, "Kara Kutu", 9)) { memcpy(rsp + i, "Kotu Isim", 9); break; }
			rc_badname = frame_tx(w, freq, rsp, flen);

			/* 5b. Gecerli ProbeRsp x12: ilk 10 OK, son 2 -EBUSY (10/sn hiz siniri) */
			flen = prbrsp_olustur(rsp, sizeof(rsp), peer, mymac, ch);
			for (int i = 0; i < 12; i++) {
				int trc = frame_tx(w, freq, rsp, flen);
				if (trc == 0) ok_n++;
				else if (trc == -EBUSY) busy_n++;
				else err_n++;
			}
		} else {
			rc_badname = -ETIMEDOUT;
		}
		roc_cancel(w, ck);
		p2p_stop(w);
		p2p_del(w);
		printf("e1b-test noroc=%d unseen=%d action=%d badname=%d prbreq=%d tx_ok=%d tx_busy=%d tx_err=%d\n",
		       rc_noroc, rc_unseen, rc_action, rc_badname, rx_n, ok_n, busy_n, err_n);
		return (rc_noroc == 0 || rc_unseen == 0 || rc_action == 0 || rc_badname == 0 || rx_n == 0 || ok_n != 10 || busy_n != 2 || err_n != 0);
	} else if (!strcmp(argv[1], "e1b-dinle") && argc > 5) {
		/* Gercek cihaz/kesif: ch 1/6/11 ROC dongusu (<= %50 gorev orani), her P2P ProbeReq'e ProbeRsp TX */
		static const unsigned frq[3] = { 2412, 2437, 2462 };
		int phy = (int)parse_u64(argv[2]), tur = (int)parse_u64(argv[3]);
		unsigned dur = (unsigned)parse_u64(argv[4]), bkl = (unsigned)parse_u64(argv[5]);
		unsigned long long w = 0;
		unsigned char mymac[6] = { 0 };
		int rc, roc_ok = 0, roc_fail = 0, exp_tot = 0, prbreq_tot = 0, tx_ok = 0, tx_err = 0;

		rc = p2p_add_mac(phy, &w, mymac);
		if (rc) { printf("e1b-dinle p2p-add rc=%d\n", rc); return 1; }
		reg(1, w, 0, 0x0040, (unsigned char *)"", 0);
		rc = p2p_start(w);
		if (rc) { printf("e1b-dinle p2p-start rc=%d\n", rc); p2p_del(w); return 1; }
		for (int i = 0; i < tur; i++) {
			unsigned long long ck = 0;
			int ex = 0, pq = 0, to = 0, te = 0;
			unsigned f = frq[i % 3];
			rc = roc_req(w, f, dur, &ck);
			if (rc == 0) {
				roc_ok++;
				e1b_roc_dinle_yanitla(w, f, ck, mymac, (int)dur + 1200, &ex, &pq, &to, &te);
				exp_tot += ex; prbreq_tot += pq; tx_ok += to; tx_err += te;
			} else {
				roc_fail++;
			}
			if (bkl) usleep(bkl * 1000u);
		}
		p2p_stop(w);
		p2p_del(w);
		printf("e1b-dinle tur=%d roc_ok=%d roc_fail=%d exp=%d prbreq=%d tx_ok=%d tx_err=%d\n",
		       tur, roc_ok, roc_fail, exp_tot, prbreq_tot, tx_ok, tx_err);
		return roc_ok == 0;
	} else if (!strcmp(argv[1], "reg") && argc > 3) {
		unsigned char mt[16]; int ml = 0, wd = !strncmp(argv[2], "wdev:", 5), rc;
		unsigned long long id = parse_u64(argv[2] + (wd ? 5 : 3));
		if (argc > 4) for (const char *p = argv[4]; p[0] && p[1] && ml < 16; p += 2) { char t[3] = { p[0], p[1], 0 }; mt[ml++] = (unsigned char)parse_hex(t); }
		rc = reg(wd, id, (int)id, (unsigned short)parse_hex(argv[3]), mt, ml);
		printf("reg rc=%d\n", rc); return rc != 0;
	} else if (!strcmp(argv[1], "dinle") && argc > 3) {
		int wd = !strncmp(argv[2], "wdev:", 5);
		unsigned long long id = parse_u64(wd ? argv[2] + 5 : (!strncmp(argv[2], "if:", 3) ? argv[2] + 3 : argv[2]));
		dinle(wd, id, (int)parse_u64(argv[3])); return 0;
	} else if (!strcmp(argv[1], "loop") && argc > 4) {
		int phy = (int)parse_u64(argv[2]), n = (int)parse_u64(argv[3]), ifx = (int)parse_u64(argv[4]);
		int ok_add = 0, ok_reg = 0, ok_del = 0, fail = 0, i, rc;
		unsigned char act[1] = { 0x04 };
		if (reg(0, 0, ifx, 0x0040, (unsigned char *)"", 0)) fail++;
		rc = reg(0, 0, ifx, 0x00d0, act, 1); if (rc) fail++;
		for (i = 0; i < n; i++) {
			unsigned long long w = 0;
			if (p2p_add(phy, &w)) { fail++; continue; }
			ok_add++;
			if (!reg(1, w, 0, 0x0040, (unsigned char *)"", 0) && !reg(1, w, 0, 0x00d0, act, 1)) ok_reg++; else fail++;
			if (!p2p_del(w)) ok_del++; else fail++;
		}
		printf("loop n=%d add=%d reg=%d del=%d fail=%d\n", n, ok_add, ok_reg, ok_del, fail); return fail != 0;
	}
	return 64;
}
