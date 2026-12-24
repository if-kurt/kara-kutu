/* SPDX-License-Identifier: GPL-2.0 */
/*
 * kk-bt-kopru.c (G153-B): Hi1102 BFGX UART4 (/dev/ttyAMA4) <-> /dev/vhci (hci0)
 * kullanici alani koprusu.
 *
 * Guvenlik ve protokol kurallari (BT-ONAY-TABLOSU U1-U6, G153-B):
 *  - Yalniz Bluetooth (BT_MSG = 0x01) ve onayli 5 SYS_MSG komutu:
 *      U1: SYS_CFG_PL_DISABLE_PM  (0x12)
 *      U2: SYS_CFG_BT_DISABLE_PM  (0x14)
 *      U3: SYS_CFG_OPEN_BT        (0x00)
 *      U5: SYS_CFG_CLOSE_BT       (0x01)
 *      U6: SYS_CFG_SHUTDOWN_SLP   (0x10)
 *    FM / GNSS / NFC / IR mesajlari HIC GONDERILMEZ; gelen baska tip dusurulur.
 *  - OGF 0x3F (vendor-specific HCI komutlari) VARSAYILAN ENGELLI: BCPU'ya
 *    iletilemez; /dev/vhci'ye standart Command Complete (status=0x01) donulur.
 *    Efuse, NV, RF kalibrasyon veya bellek yazan hicbir komut gecmez.
 *  - Kural 22: BT MAC (BD_ADDR) veya paket yuku ASLA loglanmaz; yalniz sayac
 *    ve durum gecisleri yazilir.
 */
#define _GNU_SOURCE
#include <asm/termbits.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define PS_START		0x7eu
#define PS_END			0x7eu
#define PS_TYPE_SYS		0x00u
#define PS_TYPE_BT		0x01u
#define PS_MAX_FRAME		1600u
#define BT_MAX_PAYLOAD		1500u

/* Onayli SYS_MSG komutlari (Host -> BCPU) */
#define SYS_CFG_OPEN_BT		0x00u	/* U3 */
#define SYS_CFG_CLOSE_BT	0x01u	/* U5 */
#define SYS_CFG_SHUTDOWN_SLP	0x10u	/* U6 */
#define SYS_CFG_PL_DISABLE_PM	0x12u	/* U1 */
#define SYS_CFG_BT_DISABLE_PM	0x14u	/* U2 */

/* BCPU -> Host SYS_MSG bildirimleri */
#define SYS_INF_PF_INIT		0x00u
#define SYS_INF_BT_INIT		0x01u
#define SYS_INF_BT_EXIT		0x07u

/* HCI H:4 paket tipleri */
#define HCI_COMMAND_PKT		0x01u
#define HCI_ACLDATA_PKT		0x02u
#define HCI_SCODATA_PKT		0x03u
#define HCI_EVENT_PKT		0x04u
#define HCI_VENDOR_PKT		0xffu

static volatile sig_atomic_t g_dur = 0;

static unsigned int parse_u32(const char *s)
{
	unsigned int v = 0;

	if (!s)
		return 0;
	while (*s >= '0' && *s <= '9') {
		v = v * 10u + (unsigned int)(*s - '0');
		s++;
	}
	return v;
}

static void sinyal_al(int sig)
{
	(void)sig;
	g_dur = 1;
}

static uint64_t simdi_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int sysfs_yaz(const char *yol, const char *deger)
{
	int fd;
	ssize_t n;
	size_t l;

	if (!yol || strcmp(yol, "none") == 0)
		return 0;
	fd = open(yol, O_WRONLY);
	if (fd < 0) {
		fprintf(stderr, "kk-bt-kopru: %s acilamadi: %s\n", yol, strerror(errno));
		return -1;
	}
	l = strlen(deger);
	n = write(fd, deger, l);
	close(fd);
	if (n < 0 || (size_t)n != l) {
		fprintf(stderr, "kk-bt-kopru: %s <- '%s' basarisiz: %s\n", yol, deger, strerror(errno));
		return -1;
	}
	return 0;
}

static int tty_ayarla(int fd, unsigned int baud, int crtscts)
{
	struct termios2 t2;

	memset(&t2, 0, sizeof(t2));
	if (ioctl(fd, TCGETS2, &t2) < 0) {
		/* Sahte PTY veya termios2 desteklemeyen test fd'si */
		fprintf(stderr, "kk-bt-kopru: uyari: TCGETS2 basarisiz (%s), ham devam\n", strerror(errno));
		return 0;
	}
	t2.c_iflag = 0;
	t2.c_oflag = 0;
	t2.c_lflag = 0;
	t2.c_cflag &= ~(CBAUD | PARENB | CSTOPB | CSIZE | CRTSCTS);
	t2.c_cflag |= (CS8 | CREAD | CLOCAL | BOTHER);
	if (crtscts)
		t2.c_cflag |= CRTSCTS;
	t2.c_ispeed = baud;
	t2.c_ospeed = baud;
	t2.c_cc[VMIN] = 1;
	t2.c_cc[VTIME] = 0;
	if (ioctl(fd, TCSETS2, &t2) < 0) {
		fprintf(stderr, "kk-bt-kopru: TCSETS2 (%u baud, crtscts=%d) basarisiz: %s\n",
			baud, crtscts, strerror(errno));
		return -1;
	}
	ioctl(fd, TCFLSH, 2); /* TCIOFLUSH */
	return 0;
}

static int tam_yaz(int fd, const uint8_t *buf, size_t len)
{
	size_t off = 0;

	while (off < len) {
		ssize_t n = write(fd, buf + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				struct pollfd p = { .fd = fd, .events = POLLOUT };
				if (poll(&p, 1, 500) <= 0)
					return -1;
				continue;
			}
			return -1;
		}
		off += (size_t)n;
	}
	return 0;
}

static int ps_gonder(int tty_fd, uint8_t tur, const uint8_t *yuk, size_t yuk_len)
{
	uint8_t cer[4 + BT_MAX_PAYLOAD + 1];
	size_t top;

	if (tur != PS_TYPE_SYS && tur != PS_TYPE_BT)
		return -1;
	if (tur == PS_TYPE_SYS) {
		if (yuk_len != 1)
			return -1;
		/* Yalniz onayli U1, U2, U3, U5, U6 komutlari */
		switch (yuk[0]) {
		case SYS_CFG_OPEN_BT:
		case SYS_CFG_CLOSE_BT:
		case SYS_CFG_SHUTDOWN_SLP:
		case SYS_CFG_PL_DISABLE_PM:
		case SYS_CFG_BT_DISABLE_PM:
			break;
		default:
			fprintf(stderr, "kk-bt-kopru: RED: onay disi SYS_MSG 0x%02x\n", yuk[0]);
			return -1;
		}
	} else {
		if (yuk_len < 1 || yuk_len > BT_MAX_PAYLOAD)
			return -1;
	}

	top = 4u + yuk_len + 1u;
	cer[0] = PS_START;
	cer[1] = tur;
	cer[2] = (uint8_t)(top & 0xffu);
	cer[3] = (uint8_t)((top >> 8) & 0xffu);
	memcpy(cer + 4, yuk, yuk_len);
	cer[4 + yuk_len] = PS_END;
	return tam_yaz(tty_fd, cer, top);
}

static int sys_komut_gonder(int tty_fd, uint8_t cmd)
{
	return ps_gonder(tty_fd, PS_TYPE_SYS, &cmd, 1);
}

/* PS akis ayristiricisi */
struct ps_ayristir {
	uint8_t buf[PS_MAX_FRAME];
	size_t len;
	size_t beklenen;
	unsigned long bozuk_n;
	unsigned long sys_rx_n;
	unsigned long bt_rx_n;
	unsigned long diger_dus_n;
};

static void ps_sifirla(struct ps_ayristir *p)
{
	p->len = 0;
	p->beklenen = 0;
}

typedef void (*ps_paket_cb)(void *ctx, uint8_t tur, const uint8_t *yuk, size_t yuk_len);

static void ps_besle(struct ps_ayristir *p, const uint8_t *veri, size_t n,
		     ps_paket_cb cb, void *ctx)
{
	size_t i;

	for (i = 0; i < n; i++) {
		uint8_t b = veri[i];

		if (p->len == 0) {
			if (b != PS_START)
				continue;
			p->buf[p->len++] = b;
			continue;
		}
		if (p->len == 1 && b == PS_START) {
			/* Ardisik 0x7E senkron kaymasi -> yeni baslangic say */
			continue;
		}
		p->buf[p->len++] = b;
		if (p->len == 4) {
			uint16_t top = (uint16_t)p->buf[2] | ((uint16_t)p->buf[3] << 8);
			if (top < 6u || top > PS_MAX_FRAME) {
				p->bozuk_n++;
				ps_sifirla(p);
				if (b == PS_START)
					p->buf[p->len++] = b;
			} else {
				p->beklenen = top;
			}
			continue;
		}
		if (p->beklenen > 0 && p->len == p->beklenen) {
			if (p->buf[p->len - 1] == PS_END) {
				uint8_t tur = p->buf[1];
				size_t yuk_len = p->len - 5u;
				if (tur == PS_TYPE_SYS) {
					p->sys_rx_n++;
					cb(ctx, tur, p->buf + 4, yuk_len);
				} else if (tur == PS_TYPE_BT) {
					p->bt_rx_n++;
					cb(ctx, tur, p->buf + 4, yuk_len);
				} else {
					p->diger_dus_n++;
				}
			} else {
				p->bozuk_n++;
			}
			ps_sifirla(p);
		}
	}
}

/*
 * OGF 0x3F (vendor-specific) HCI komut suzgeci.
 * Donus: 1 = izinli (BCPU'ya gonder), 0 = engelli (Command Complete status=0x01 don).
 */
static int hci_cmd_izinli(const uint8_t *pkt, size_t len, uint16_t *opcode_out)
{
	uint16_t op;
	uint8_t ogf;

	if (len < 1)
		return 0;
	if (pkt[0] == HCI_ACLDATA_PKT || pkt[0] == HCI_SCODATA_PKT)
		return 1;
	if (pkt[0] != HCI_COMMAND_PKT)
		return 0;
	if (len < 4)
		return 0;
	op = (uint16_t)pkt[1] | ((uint16_t)pkt[2] << 8);
	if (opcode_out)
		*opcode_out = op;
	ogf = (uint8_t)((op >> 10) & 0x3fu);
	if (ogf == 0x3fu) {
		/*
		 * G153-B kosulu: tum OGF 0x3F komutlari varsayilan ENGELLI.
		 * Efuse, NV, RF kalibrasyon ve bellek yazma komutlari ASLA gecmez.
		 */
		return 0;
	}
	return 1;
}

static void vhci_cmd_complete_hata(int vhci_fd, uint16_t op, uint8_t status)
{
	uint8_t ev[7] = {
		HCI_EVENT_PKT,
		0x0eu,		/* Command Complete */
		0x04u,		/* param len */
		0x01u,		/* num hci cmd pkts */
		(uint8_t)(op & 0xffu),
		(uint8_t)((op >> 8) & 0xffu),
		status
	};
	(void)tam_yaz(vhci_fd, ev, sizeof(ev));
}

struct bekle_ctx {
	uint8_t hedef_sys;
	int bulundu;
	int hci_evt_geldi;
	uint16_t hedef_op;
	uint8_t hci_status;
	uint8_t lmp_ver, hci_ver;
	uint16_t manf;
};

static void bekle_cb(void *ctx, uint8_t tur, const uint8_t *yuk, size_t yuk_len)
{
	struct bekle_ctx *b = ctx;

	if (tur == PS_TYPE_SYS && yuk_len >= 1) {
		fprintf(stderr, "kk-bt-kopru: SYS_RX 0x%02x\n", yuk[0]);
		if (yuk[0] == b->hedef_sys)
			b->bulundu = 1;
	} else if (tur == PS_TYPE_BT && yuk_len >= 7 && yuk[0] == HCI_EVENT_PKT && yuk[1] == 0x0eu) {
		uint16_t op = (uint16_t)yuk[4] | ((uint16_t)yuk[5] << 8);
		if (op == b->hedef_op) {
			b->hci_evt_geldi = 1;
			b->hci_status = yuk[6];
			if (op == 0x1001u && yuk_len >= 15) {
				b->hci_ver = yuk[7];
				b->lmp_ver = yuk[10];
				b->manf = (uint16_t)yuk[11] | ((uint16_t)yuk[12] << 8);
			}
		}
	}
}

static int sys_bekle(int tty_fd, struct ps_ayristir *pa, uint8_t hedef, unsigned int ms)
{
	struct bekle_ctx bc;
	uint64_t son = simdi_ms() + ms;
	uint8_t buf[256];

	memset(&bc, 0, sizeof(bc));
	bc.hedef_sys = hedef;
	while (!g_dur) {
		uint64_t simdi = simdi_ms();
		struct pollfd p = { .fd = tty_fd, .events = POLLIN };
		int kalan, r;

		if (simdi >= son)
			return -1;
		kalan = (int)(son - simdi);
		r = poll(&p, 1, kalan > 200 ? 200 : kalan);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (r == 0)
			continue;
		if (p.revents & POLLIN) {
			ssize_t n = read(tty_fd, buf, sizeof(buf));
			if (n > 0) {
				ps_besle(pa, buf, (size_t)n, bekle_cb, &bc);
				if (bc.bulundu)
					return 0;
			}
		}
	}
	return -1;
}

static int hci_komut_bekle(int tty_fd, struct ps_ayristir *pa, const uint8_t *cmd,
			   size_t len, uint16_t op, struct bekle_ctx *bc, unsigned int ms)
{
	uint64_t son = simdi_ms() + ms;
	uint8_t buf[256];

	memset(bc, 0, sizeof(*bc));
	bc->hedef_sys = 0xffu;
	bc->hedef_op = op;
	if (ps_gonder(tty_fd, PS_TYPE_BT, cmd, len) < 0)
		return -1;
	while (!g_dur) {
		uint64_t simdi = simdi_ms();
		struct pollfd p = { .fd = tty_fd, .events = POLLIN };
		int kalan, r;

		if (simdi >= son)
			return -1;
		kalan = (int)(son - simdi);
		r = poll(&p, 1, kalan > 200 ? 200 : kalan);
		if (r <= 0)
			continue;
		if (p.revents & POLLIN) {
			ssize_t n = read(tty_fd, buf, sizeof(buf));
			if (n > 0) {
				ps_besle(pa, buf, (size_t)n, bekle_cb, bc);
				if (bc->hci_evt_geldi)
					return 0;
			}
		}
	}
	return -1;
}

struct kopru_ctx {
	int vhci_fd;
	unsigned long vhci_tx_n;
	unsigned long bt_tx_n;
	unsigned long ogf3f_engel_n;
	unsigned long vhci_vendor_atla_n;
};

static void kopru_rx_cb(void *ctx, uint8_t tur, const uint8_t *yuk, size_t yuk_len)
{
	struct kopru_ctx *k = ctx;

	if (tur == PS_TYPE_SYS) {
		if (yuk_len >= 1)
			fprintf(stderr, "kk-bt-kopru: SYS_RX 0x%02x\n", yuk[0]);
		return;
	}
	if (tur == PS_TYPE_BT && yuk_len >= 2) {
		/* Kural 22: paket yuku ve BD_ADDR ASLA loglanmaz */
		if (tam_yaz(k->vhci_fd, yuk, yuk_len) == 0)
			k->vhci_tx_n++;
	}
}

int main(int argc, char **argv)
{
	const char *tty_yol = "/dev/ttyAMA4";
	const char *vhci_yol = "/dev/vhci";
	const char *bcpu_yol = "/sys/kernel/kk_m3b/bcpu";
	unsigned int baud = 5000000u;
	int crtscts = 1;
	int only_init = 0;
	int skip_bcpu_close = 0;
	int vhci_fd_override = -1;
	int tty_fd = -1, vhci_fd = -1;
	int bcpu_acildi = 0, bt_acildi = 0;
	int rc = 1;
	struct ps_ayristir pa;
	struct kopru_ctx kc;
	int i;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--tty") == 0 && i + 1 < argc)
			tty_yol = argv[++i];
		else if (strcmp(argv[i], "--vhci") == 0 && i + 1 < argc)
			vhci_yol = argv[++i];
		else if (strcmp(argv[i], "--vhci-fd") == 0 && i + 1 < argc)
			vhci_fd_override = (int)parse_u32(argv[++i]);
		else if (strcmp(argv[i], "--bcpu-path") == 0 && i + 1 < argc)
			bcpu_yol = argv[++i];
		else if (strcmp(argv[i], "--baud") == 0 && i + 1 < argc)
			baud = parse_u32(argv[++i]);
		else if (strcmp(argv[i], "--crtscts") == 0 && i + 1 < argc)
			crtscts = (int)parse_u32(argv[++i]);
		else if (strcmp(argv[i], "--only-init") == 0)
			only_init = 1;
		else if (strcmp(argv[i], "--no-bcpu-close") == 0)
			skip_bcpu_close = 1;
		else {
			fprintf(stderr, "kullanim: %s [--tty /dev/ttyAMA4] [--baud 5000000] [--crtscts 1|0] [--bcpu-path yol|none] [--vhci /dev/vhci] [--only-init]\n", argv[0]);
			return 64;
		}
	}

	signal(SIGINT, sinyal_al);
	signal(SIGTERM, sinyal_al);
	signal(SIGPIPE, SIG_IGN);
	setvbuf(stderr, NULL, _IOLBF, 0);

	memset(&pa, 0, sizeof(pa));
	memset(&kc, 0, sizeof(kc));

	tty_fd = open(tty_yol, O_RDWR | O_NOCTTY | O_NONBLOCK);
	if (tty_fd < 0) {
		fprintf(stderr, "kk-bt-kopru: %s acilamadi: %s\n", tty_yol, strerror(errno));
		return 1;
	}
	if (tty_ayarla(tty_fd, baud, crtscts) < 0)
		goto kapat;

	fprintf(stderr, "kk-bt-kopru: tty=%s baud=%u crtscts=%d hazir; M1 bcpu aciliyor...\n",
		tty_yol, baud, crtscts);
	if (sysfs_yaz(bcpu_yol, "ac") < 0)
		goto kapat;
	bcpu_acildi = 1;

	if (sys_bekle(tty_fd, &pa, SYS_INF_PF_INIT, 250) == 0) {
		fprintf(stderr, "kk-bt-kopru: BCPU PF_INIT alindi; U1+U2+U3 gonderiliyor...\n");
	} else {
		/* 4.9 plat_pm.c: BCPU acilinca bfg_wake_host (W7/CTS) ile hazir olur, PF_INIT beklemez */
		fprintf(stderr, "kk-bt-kopru: PF_INIT yok (250 ms), BCPU acik -> U1+U2+U3 gonderiliyor...\n");
	}

	if (sys_komut_gonder(tty_fd, SYS_CFG_PL_DISABLE_PM) < 0 ||
	    sys_komut_gonder(tty_fd, SYS_CFG_BT_DISABLE_PM) < 0 ||
	    sys_komut_gonder(tty_fd, SYS_CFG_OPEN_BT) < 0) {
		fprintf(stderr, "kk-bt-kopru: U1/U2/U3 gonderilemedi\n");
		goto kapat;
	}
	if (sys_bekle(tty_fd, &pa, SYS_INF_BT_INIT, 3000) < 0) {
		fprintf(stderr, "kk-bt-kopru: SYS_INF_BT_INIT (0x01) zaman asimi (3000 ms)\n");
		goto kapat;
	}
	bt_acildi = 1;
	fprintf(stderr, "kk-bt-kopru: BT_INIT alindi (BCPU + BT hazir)\n");

	if (only_init) {
		static const uint8_t cmd_reset[4] = { 0x01, 0x03, 0x0c, 0x00 };
		static const uint8_t cmd_ver[4]   = { 0x01, 0x01, 0x10, 0x00 };
		struct bekle_ctx bc;

		if (hci_komut_bekle(tty_fd, &pa, cmd_reset, sizeof(cmd_reset), 0x0c03u, &bc, 2000) < 0) {
			fprintf(stderr, "kk-bt-kopru: HCI_Reset zaman asimi\n");
			goto kapat;
		}
		fprintf(stderr, "kk-bt-kopru: HCI_Reset status=0x%02x\n", bc.hci_status);
		if (hci_komut_bekle(tty_fd, &pa, cmd_ver, sizeof(cmd_ver), 0x1001u, &bc, 2000) < 0) {
			fprintf(stderr, "kk-bt-kopru: HCI_Read_Local_Version zaman asimi\n");
			goto kapat;
		}
		fprintf(stderr, "kk-bt-kopru: HCI_Version status=0x%02x hci=0x%02x lmp=0x%02x manf=0x%04x\n",
			bc.hci_status, bc.hci_ver, bc.lmp_ver, bc.manf);
		rc = (bc.hci_status == 0) ? 0 : 1;
		goto kapat;
	}

	if (vhci_fd_override >= 0) {
		vhci_fd = vhci_fd_override;
	} else {
		uint8_t ac_pkt[2] = { HCI_VENDOR_PKT, 0x00u }; /* HCI_PRIMARY */
		vhci_fd = open(vhci_yol, O_RDWR | O_NONBLOCK);
		if (vhci_fd < 0) {
			fprintf(stderr, "kk-bt-kopru: %s acilamadi: %s\n", vhci_yol, strerror(errno));
			goto kapat;
		}
		if (tam_yaz(vhci_fd, ac_pkt, sizeof(ac_pkt)) < 0) {
			fprintf(stderr, "kk-bt-kopru: /dev/vhci HCI_PRIMARY olusturulamadi: %s\n", strerror(errno));
			goto kapat;
		}
	}
	kc.vhci_fd = vhci_fd;
	fprintf(stderr, "kk-bt-kopru: VHCI koprusu ETKIN (OGF 0x3F engelli; BT MAC gizli)\n");

	while (!g_dur) {
		struct pollfd pfds[2] = {
			{ .fd = tty_fd,  .events = POLLIN },
			{ .fd = vhci_fd, .events = POLLIN },
		};
		uint8_t buf[2048];
		int r = poll(pfds, 2, 500);

		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (r == 0)
			continue;

		if (pfds[0].revents & POLLIN) {
			ssize_t n = read(tty_fd, buf, sizeof(buf));
			if (n > 0)
				ps_besle(&pa, buf, (size_t)n, kopru_rx_cb, &kc);
			else if (n == 0)
				break;
		}
		if (pfds[1].revents & POLLIN) {
			ssize_t n = read(vhci_fd, buf, sizeof(buf));
			if (n > 0) {
				uint16_t op = 0;
				if (buf[0] == HCI_VENDOR_PKT) {
					kc.vhci_vendor_atla_n++;
					continue;
				}
				if (!hci_cmd_izinli(buf, (size_t)n, &op)) {
					kc.ogf3f_engel_n++;
					fprintf(stderr, "kk-bt-kopru: ENGEL OGF=0x3F/gecersiz op=0x%04x (#%lu)\n",
						op, kc.ogf3f_engel_n);
					if (buf[0] == HCI_COMMAND_PKT && n >= 4)
						vhci_cmd_complete_hata(vhci_fd, op, 0x01u);
					continue;
				}
				if (ps_gonder(tty_fd, PS_TYPE_BT, buf, (size_t)n) == 0)
					kc.bt_tx_n++;
			} else if (n == 0) {
				break;
			}
		}
		if ((pfds[0].revents | pfds[1].revents) & (POLLERR | POLLHUP))
			break;
	}
	rc = 0;

kapat:
	fprintf(stderr, "kk-bt-kopru: kapaniyor (bt_tx=%lu bt_rx=%lu vhci_tx=%lu ogf3f_engel=%lu bozuk=%lu diger_dus=%lu)\n",
		kc.bt_tx_n, pa.bt_rx_n, kc.vhci_tx_n, kc.ogf3f_engel_n, pa.bozuk_n, pa.diger_dus_n);
	if (vhci_fd >= 0 && vhci_fd_override < 0)
		close(vhci_fd);
	if (tty_fd >= 0 && bt_acildi) {
		g_dur = 0; /* kapanis beklemesi kesilmesin */
		(void)sys_komut_gonder(tty_fd, SYS_CFG_CLOSE_BT);
		if (sys_bekle(tty_fd, &pa, SYS_INF_BT_EXIT, 1500) == 0)
			fprintf(stderr, "kk-bt-kopru: BT_EXIT alindi\n");
		(void)sys_komut_gonder(tty_fd, SYS_CFG_SHUTDOWN_SLP);
		usleep(50000);
	}
	if (tty_fd >= 0)
		close(tty_fd);
	if (bcpu_acildi && !skip_bcpu_close)
		(void)sysfs_yaz(bcpu_yol, "kapa");
	return rc;
}
