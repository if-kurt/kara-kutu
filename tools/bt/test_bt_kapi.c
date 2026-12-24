/* SPDX-License-Identifier: GPL-2.0 */
/* Host birim testi: kk-bt-karar.h (W1-W5 beyaz liste, geri okuma, geri alma, negatifler) */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "kk-bt-karar.h" /* pass -I<linux-kirin710>/drivers/misc */

struct sahte {
	uint32_t perclken2, perstat2, perrststat2, clkmux, clkdiv, clkgt;
	uint32_t pmx[4], cfg[4];
	int boz_w1, boz_w1b, boz_w1c, boz_w2, boz_w3, boz_w4, boz_w5;
	int log_n;
	int yasak_yazma;
	int sira_hata;
};

static uint32_t s_rd(void *ctx, int blok, uint32_t off)
{
	struct sahte *s = ctx;
	if (blok == KK_BT_B_CRG) {
		switch (off) {
		case KK_BT_PERCLKEN2: return s->perclken2;
		case KK_BT_PERSTAT2: return s->perstat2;
		case KK_BT_PERRSTSTAT2: return s->perrststat2;
		case KK_BT_CLKMUX_UARTH: return s->clkmux;
		case KK_BT_CLKDIV_UARTH: return s->clkdiv;
		case KK_BT_CLKGT_UARTH: return s->clkgt;
		default: assert(0 && "bilinmeyen CRG okuma");
		}
	}
	if (blok == KK_BT_B_PMX) { assert(off < 16 && (off & 3) == 0); return s->pmx[off >> 2]; }
	if (blok == KK_BT_B_CFG) { assert(off < 16 && (off & 3) == 0); return s->cfg[off >> 2]; }
	assert(0);
	return 0;
}

static void s_wr(void *ctx, int blok, uint32_t off, uint32_t val)
{
	struct sahte *s = ctx;
	if (blok == KK_BT_B_CRG) {
		if (off == KK_BT_CLKDIV_UARTH) {
			/* Kapi kapaliyken uygulanmali! */
			if (s->clkgt & KK_BT_CLKGT_BIT) s->sira_hata++;
			if (!s->boz_w1b && ((val & KK_BT_CLKDIV_HIWORD) == KK_BT_CLKDIV_HIWORD)) {
				s->clkdiv = (s->clkdiv & ~KK_BT_CLKDIV_MASKE) | (val & KK_BT_CLKDIV_MASKE);
			}
			return;
		}
		if (off == KK_BT_CLKMUX_UARTH) {
			if (s->clkgt & KK_BT_CLKGT_BIT) s->sira_hata++;
			if (!s->boz_w1c) {
				if (val == KK_BT_CLKMUX_AC) s->clkmux |= KK_BT_CLKMUX_BIT;
				else if (val == KK_BT_CLKMUX_KAPA) s->clkmux &= ~KK_BT_CLKMUX_BIT;
			}
			return;
		}
		if (off == KK_BT_CLKGT_UARTH) {
			if (!s->boz_w1) {
				if (val == KK_BT_CLKGT_AC) s->clkgt |= KK_BT_CLKGT_BIT;
				else if (val == KK_BT_CLKGT_KAPA) s->clkgt &= ~KK_BT_CLKGT_BIT;
			}
			return;
		}
		if (off == KK_BT_PEREN2 && val == KK_BT_UART4_BIT) {
			if (!s->boz_w2) { s->perclken2 |= KK_BT_UART4_BIT; s->perstat2 |= KK_BT_UART4_BIT; }
			return;
		}
		if (off == KK_BT_PERDIS2 && val == KK_BT_UART4_BIT) {
			s->perclken2 &= ~KK_BT_UART4_BIT; s->perstat2 &= ~KK_BT_UART4_BIT;
			return;
		}
		if (off == KK_BT_PERRSTDIS2 && val == KK_BT_UART4_BIT) {
			if (!s->boz_w3) s->perrststat2 &= ~KK_BT_UART4_BIT;
			return;
		}
		if (off == KK_BT_PERRSTEN2 && val == KK_BT_UART4_BIT) {
			s->perrststat2 |= KK_BT_UART4_BIT;
			return;
		}
		s->yasak_yazma++;
		return;
	}
	if (blok == KK_BT_B_PMX) {
		if (!s->boz_w4 || val == 0) s->pmx[off >> 2] = val;
		return;
	}
	if (blok == KK_BT_B_CFG) {
		if (!s->boz_w5 || val != kk_bt_cfg_hedef((int)(off >> 2))) s->cfg[off >> 2] = val;
		return;
	}
	s->yasak_yazma++;
}

static void s_log(void *ctx, const char *satir)
{
	struct sahte *s = ctx;
	(void)satir;
	s->log_n++;
}

static void oku_doldur(struct sahte *s, struct kk_bt_oku *o)
{
	o->clken2 = s->perclken2; o->stat2 = s->perstat2; o->rst2 = s->perrststat2;
	o->clkmux = s->clkmux; o->clkdiv = s->clkdiv; o->clkgt = s->clkgt;
	for (int i = 0; i < 4; i++) { o->pmx[i] = s->pmx[i]; o->cfg[i] = s->cfg[i]; }
}

int main(void)
{
	/* 1. Taban ve boyut dogrulamasi */
	assert(kk_bt_taban_ok(0xfff35000ULL, 0xf8, 0xe896c074ULL, 0x10, 0xe896c87cULL, 0x10, 0xfdf01000ULL));
	assert(!kk_bt_taban_ok(0xfff35000ULL, 0xf4, 0xe896c074ULL, 0x10, 0xe896c87cULL, 0x10, 0xfdf01000ULL));
	assert(!kk_bt_taban_ok(0xe8a0e000ULL, 0x1000, 0xe896c074ULL, 0x10, 0xe896c87cULL, 0x10, 0xfdf01000ULL)); /* gpio3.6 RED */
	assert(!kk_bt_taban_ok(0xfff35000ULL, 0xf8, 0xe896c074ULL, 0x10, 0xe896c87cULL, 0x10, 0xfdf05000ULL));

	/* 2. UART4 okuma kapisi: W2+W3 olmadan ASLA okunmaz */
	assert(!kk_bt_uart_okunur(0, 0, KK_BT_UART4_BIT));
	assert(!kk_bt_uart_okunur(KK_BT_UART4_BIT, 0, 0));
	assert(!kk_bt_uart_okunur(KK_BT_UART4_BIT, KK_BT_UART4_BIT, KK_BT_UART4_BIT));
	assert(kk_bt_uart_okunur(KK_BT_UART4_BIT, KK_BT_UART4_BIT, 0));

	/* 3. Beyaz liste negatifleri (yanlis ofset/deger/bit) */
	assert(!kk_bt_yazma_izinli(KK_BT_B_CRG, KK_BT_PEREN2, 1u << 15, NULL));
	assert(!kk_bt_yazma_izinli(KK_BT_B_CRG, 0x000, KK_BT_UART4_BIT, NULL));
	assert(!kk_bt_yazma_izinli(KK_BT_B_CRG, KK_BT_CLKGT_UARTH, 0x01000100u, NULL)); /* SDIO biti RED */
	assert(!kk_bt_yazma_izinli(KK_BT_B_CRG, KK_BT_CLKDIV_UARTH, 0xf0003000u, NULL)); /* hedef disi div RED */
	assert(!kk_bt_yazma_izinli(KK_BT_B_CRG, KK_BT_CLKDIV_UARTH, 0x00002000u, NULL)); /* hiword eksik RED */
	assert(!kk_bt_yazma_izinli(KK_BT_B_CRG, KK_BT_CLKMUX_UARTH, 0x00200020u, NULL)); /* b5 RED */
	assert(kk_bt_yazma_izinli(KK_BT_B_CRG, KK_BT_CLKDIV_UARTH, 0xf0002000u, NULL));
	assert(kk_bt_yazma_izinli(KK_BT_B_CRG, KK_BT_CLKMUX_UARTH, 0x00100010u, NULL));
	assert(!kk_bt_yazma_izinli(KK_BT_B_PMX, 0, 2, NULL));
	assert(!kk_bt_yazma_izinli(KK_BT_B_PMX, 16, 1, NULL));
	assert(!kk_bt_yazma_izinli(KK_BT_B_CFG, 0, 0x11, NULL));  /* idx 0 yalniz 0x10 */
	assert(!kk_bt_yazma_izinli(KK_BT_B_CFG, 8, 0x10, NULL));  /* idx 2 yalniz 0x11 */
	assert(kk_bt_yazma_izinli(KK_BT_B_CFG, 8, 0x11, NULL));

	/* 4. Tam soguk acilis -> W1b + W1c + W1..W5 (13 yazma) -> temiz geri alma (kapi kapaliyken!) */
	{
		struct sahte s = { .perrststat2 = KK_BT_UART4_BIT, .clkdiv = 0x00005000u, .cfg = { 0x00, 0x00, 0x02, 0x00 } };
		struct kk_bt_io io = { &s, s_rd, s_wr, s_log };
		struct kk_bt_oku o; struct kk_bt_kayit kay = {0};
		unsigned int yazma = 0;
		oku_doldur(&s, &o);
		assert(kk_bt_hazirla(&io, &o, &kay, &yazma) == 0);
		assert(yazma == 13); /* W1b + W1c + W1 + W2 + W3 + 4*W4 + 4*W5 */
		assert(s.sira_hata == 0);
		assert(kk_bt_uart_okunur(s.perclken2, s.perstat2, s.perrststat2));
		assert(((s.clkdiv & KK_BT_CLKDIV_MASKE) >> KK_BT_CLKDIV_SHIFT) == 2u);
		assert(s.clkmux & KK_BT_CLKMUX_BIT);
		assert(s.clkgt & KK_BT_CLKGT_BIT);
		assert(s.pmx[0] == 1 && s.pmx[3] == 1);
		assert(s.cfg[0] == 0x10 && s.cfg[2] == 0x11 && s.cfg[3] == 0x10);
		assert(kk_bt_geri_al(&io, &kay, &yazma) == 0);
		assert(yazma == 26);
		assert(s.sira_hata == 0);
		assert(!(s.perstat2 & KK_BT_UART4_BIT));
		assert(s.perrststat2 & KK_BT_UART4_BIT);
		assert(!(s.clkgt & KK_BT_CLKGT_BIT));
		assert(!(s.clkmux & KK_BT_CLKMUX_BIT));
		assert(((s.clkdiv & KK_BT_CLKDIV_MASKE) >> KK_BT_CLKDIV_SHIFT) == 5u);
		assert(s.pmx[0] == 0 && s.pmx[3] == 0);
		assert(s.cfg[0] == 0x00 && s.cfg[2] == 0x02 && s.cfg[3] == 0x00);
		assert(kay.biz_actik == 0 && s.yasak_yazma == 0);
	}

	/* 5. Zaten acik ("yalniz ...sa" kapisi): 0 yazma, geri almada da 0 yazma */
	{
		struct sahte s = {
			.perclken2 = KK_BT_UART4_BIT, .perstat2 = KK_BT_UART4_BIT,
			.perrststat2 = 0, .clkmux = KK_BT_CLKMUX_BIT,
			.clkdiv = 0x00002000u, .clkgt = KK_BT_CLKGT_BIT,
			.pmx = {1, 1, 1, 1}, .cfg = {0x10, 0x10, 0x11, 0x10}
		};
		struct kk_bt_io io = { &s, s_rd, s_wr, s_log };
		struct kk_bt_oku o; struct kk_bt_kayit kay = {0};
		unsigned int yazma = 0;
		oku_doldur(&s, &o);
		assert(kk_bt_hazirla(&io, &o, &kay, &yazma) == 0);
		assert(yazma == 0 && kay.biz_actik == 0);
		assert(kk_bt_geri_al(&io, &kay, &yazma) == 0);
		assert(yazma == 0);
	}

	/* 6. Beklenmedik pmx (2) -> on denetim RED, 0 yazma */
	{
		struct sahte s = { .perrststat2 = KK_BT_UART4_BIT, .pmx = {0, 2, 0, 0} };
		struct kk_bt_io io = { &s, s_rd, s_wr, s_log };
		struct kk_bt_oku o; struct kk_bt_kayit kay = {0};
		unsigned int yazma = 0;
		oku_doldur(&s, &o);
		assert(kk_bt_hazirla(&io, &o, &kay, &yazma) == -1);
		assert(yazma == 0);
	}

	/* 7. Geri okuma hatasi (W5 bozuk) -> W1b/W1c/W1..W4 otomatik geri alinir! */
	{
		struct sahte s = { .perrststat2 = KK_BT_UART4_BIT, .clkdiv = 0x00004000u, .boz_w5 = 1 };
		struct kk_bt_io io = { &s, s_rd, s_wr, s_log };
		struct kk_bt_oku o; struct kk_bt_kayit kay = {0};
		unsigned int yazma = 0;
		oku_doldur(&s, &o);
		assert(kk_bt_hazirla(&io, &o, &kay, &yazma) == -52);
		assert(s.sira_hata == 0);
		assert(!(s.perstat2 & KK_BT_UART4_BIT));
		assert(s.perrststat2 & KK_BT_UART4_BIT);
		assert(!(s.clkgt & KK_BT_CLKGT_BIT));
		assert(!(s.clkmux & KK_BT_CLKMUX_BIT));
		assert(((s.clkdiv & KK_BT_CLKDIV_MASKE) >> KK_BT_CLKDIV_SHIFT) == 4u);
		assert(s.pmx[0] == 0 && s.pmx[3] == 0);
		assert(kay.biz_actik == 0);
	}

	/* 8. W2 bozuk -> W1/W1c/W1b otomatik geri alinir */
	{
		struct sahte s = { .perrststat2 = KK_BT_UART4_BIT, .clkdiv = 0x00001000u, .boz_w2 = 1 };
		struct kk_bt_io io = { &s, s_rd, s_wr, s_log };
		struct kk_bt_oku o; struct kk_bt_kayit kay = {0};
		unsigned int yazma = 0;
		oku_doldur(&s, &o);
		assert(kk_bt_hazirla(&io, &o, &kay, &yazma) == -21);
		assert(s.sira_hata == 0);
		assert(!(s.clkgt & KK_BT_CLKGT_BIT));
		assert(!(s.clkmux & KK_BT_CLKMUX_BIT));
		assert(((s.clkdiv & KK_BT_CLKDIV_MASKE) >> KK_BT_CLKDIV_SHIFT) == 1u);
		assert(kay.biz_actik == 0);
	}

	/* 9. Kapi acikken W1b/W1c degisimi RED (-12 / -15), 0 yazma */
	{
		struct sahte s = { .clkgt = KK_BT_CLKGT_BIT, .clkdiv = 0x00001000u };
		struct kk_bt_io io = { &s, s_rd, s_wr, s_log };
		struct kk_bt_oku o; struct kk_bt_kayit kay = {0};
		unsigned int yazma = 0;
		oku_doldur(&s, &o);
		assert(kk_bt_hazirla(&io, &o, &kay, &yazma) == -12);
		assert(yazma == 0);
	}
	{
		struct sahte s = { .clkgt = KK_BT_CLKGT_BIT, .clkdiv = 0x00002000u, .clkmux = 0 };
		struct kk_bt_io io = { &s, s_rd, s_wr, s_log };
		struct kk_bt_oku o; struct kk_bt_kayit kay = {0};
		unsigned int yazma = 0;
		oku_doldur(&s, &o);
		assert(kk_bt_hazirla(&io, &o, &kay, &yazma) == -15);
		assert(yazma == 0);
	}

	printf("test_bt_kapi: TUM 9 GRUP GECTI (0 hata)\n");
	return 0;
}
